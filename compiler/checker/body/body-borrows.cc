// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::checker::body::detail {

namespace {

using type::semantic::Mutability;
using type::semantic::RawPointerTypeData;
using type::semantic::ReferenceTypeData;

bool isConstantOwnerLocal(const CheckerBoundModuleView& boundModule, ast::NodeId reference) {
  auto binding = resolvedOwnerLocal(boundModule.bindings(), reference);
  if (binding == zc::none) return false;
  const auto& tree = boundModule.tree();
  for (const auto& local : boundModule.definitions().ownerLocalBindings()) {
    if (local.binding != ZC_ASSERT_NONNULL(binding)) continue;
    const auto& site = local.site.value();
    if (!site.is<binder::PatternBindingSite>()) return false;
    const auto& pattern = site.get<binder::PatternBindingSite>();
    if (!tree.contains(pattern.introducer) ||
        tree.node(pattern.introducer).kind != ast::SyntaxKind::VariableDeclarator) {
      return false;
    }
    for (auto parent = tree.parentOf(pattern.introducer); tree.contains(parent);
         parent = tree.parentOf(parent)) {
      const auto& declaration = tree.node(parent);
      if (declaration.kind != ast::SyntaxKind::LetStmt) continue;
      return static_cast<ast::BindingDeclarationKind>(
                 declaration.payload.words[ast::kLetStmtKindWord]) ==
             ast::BindingDeclarationKind::Const;
    }
    return false;
  }
  return false;
}

bool isDereference(const ast::Tree& tree, ast::NodeId node) {
  return tree.contains(node) && tree.node(node).kind == ast::SyntaxKind::UnaryExpression &&
         static_cast<ast::UnaryOperatorKind>(
             tree.node(node).payload.words[ast::kUnaryExpressionOpWord]) ==
             ast::UnaryOperatorKind::Deref;
}

ast::NodeId unaryOperand(const ast::Tree& tree, ast::NodeId node) {
  return ast::NodeId(tree.node(node).payload.words[ast::kUnaryExpressionOperandWord]);
}

struct BorrowPlace final {
  identity::SemanticTypeId type;
  bool writable;
};

struct Indirection final {
  BorrowPlace place;
  bool isRawPointer;
};

zc::Maybe<identity::SemanticTypeId> referenceSourceType(
    const BodyCheckingInput& input, ast::NodeId source,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  ZC_IF_SOME(entry, factEntry(nodeTypes, source)) { return entry.value; }
  ZC_IF_SOME(type, ownerLocalReferenceType(input, source, nodeTypes)) { return type; }
  return callableParameterReferenceType(input, source);
}

zc::Maybe<Indirection> dereferenceShape(const BodyCheckingInput& input,
                                        identity::SemanticTypeId type) {
  ZC_IF_SOME(data, lookupTypeData(input, type)) {
    if (data.is<ReferenceTypeData>()) {
      const auto& reference = data.get<ReferenceTypeData>();
      return Indirection{{reference.referent, reference.mutability == Mutability::Mutable}, false};
    }
    if (data.is<RawPointerTypeData>()) {
      const auto& pointer = data.get<RawPointerTypeData>();
      return Indirection{{pointer.pointee, pointer.mutability == Mutability::Mutable}, true};
    }
  }
  return zc::none;
}

bool borrowCrossesRawDereference(const BodyCheckingInput& input, ast::NodeId source,
                                 zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  while (tree.contains(source)) {
    if (isDereference(tree, source)) {
      source = unaryOperand(tree, source);
      ZC_IF_SOME(type, referenceSourceType(input, source, nodeTypes)) {
        ZC_IF_SOME(indirection, dereferenceShape(input, type)) {
          if (indirection.isRawPointer) return true;
        }
      }
      continue;
    }
    const auto& place = tree.node(source);
    switch (place.kind) {
      case ast::SyntaxKind::MemberExpression:
        source = ast::NodeId(place.payload.words[ast::kMemberExpressionObjectWord]);
        break;
      case ast::SyntaxKind::IndexExpression:
        source = ast::NodeId(place.payload.words[ast::kIndexExpressionObjectWord]);
        break;
      default:
        return false;
    }
  }
  return false;
}

zc::Maybe<BorrowPlace> referenceReborrowShape(
    const BodyCheckingInput& input, ast::NodeId dereference,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto source = unaryOperand(input.boundModule.tree(), dereference);
  ZC_IF_SOME(type, referenceSourceType(input, source, nodeTypes)) {
    ZC_IF_SOME(indirection, dereferenceShape(input, type)) {
      if (!indirection.isRawPointer) return indirection.place;
    }
  }
  return zc::none;
}

zc::Maybe<BorrowPlace> localBorrowShape(const BodyCheckingInput& input, ast::NodeId source,
                                        zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  if (resolvedOwnerLocal(input.boundModule.bindings(), source) == zc::none &&
      resolvedCallableParameter(input.boundModule.bindings(), source) == zc::none) {
    return zc::none;
  }
  ZC_IF_SOME(type, referenceSourceType(input, source, nodeTypes)) {
    return BorrowPlace{type, isMutableOwnerLocal(input.boundModule, source)};
  }
  return zc::none;
}

ast::NodeId placeRootNode(const ast::Tree& tree, ast::NodeId place) {
  while (tree.contains(place)) {
    if (isDereference(tree, place)) return place;
    const auto& syntax = tree.node(place);
    if (syntax.kind == ast::SyntaxKind::MemberExpression) {
      place = ast::NodeId(syntax.payload.words[ast::kMemberExpressionObjectWord]);
      continue;
    }
    if (syntax.kind == ast::SyntaxKind::IndexExpression) {
      place = ast::NodeId(syntax.payload.words[ast::kIndexExpressionObjectWord]);
      continue;
    }
    return place;
  }
  return place;
}

zc::Maybe<BorrowPlace> moduleBorrowShape(
    const BodyCheckingInput& input, ast::NodeId source,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  (void)nodeTypes;
  if (!input.boundModule.tree().contains(source) ||
      input.boundModule.tree().node(source).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  ZC_IF_SOME(definition, resolvedDefinition(input.boundModule.bindings(), source)) {
    auto record = input.identities.definition(definition);
    if (record == zc::none) return zc::none;
    bool isStatic = false;
    ZC_IF_SOME(entry, record) {
      if (entry.record().kind() != identity::DefinitionKind::Static) return zc::none;
      isStatic = true;
    }
    if (!isStatic) return zc::none;
    ZC_IF_SOME(signatureValue,
               valueSignatureOf(input.signatureFacts, &input.importedSignatures, definition)) {
      const bool writable = signatureValue.mutability == type::semantic::Mutability::Mutable;
      return BorrowPlace{signatureValue.type, writable};
    }
  }
  return zc::none;
}

zc::StringPtr placeName(const ast::Tree& tree, ast::NodeId place) {
  while (isDereference(tree, place)) { place = unaryOperand(tree, place); }
  if (!tree.contains(place)) return "place"_zc;
  const auto& syntax = tree.node(place);
  switch (syntax.kind) {
    case ast::SyntaxKind::IdentExpr:
      return tree.ident(ast::IdentId(syntax.payload.words[ast::kIdentExprNameWord]));
    case ast::SyntaxKind::MemberExpression:
      return tree.ident(ast::IdentId(syntax.payload.words[ast::kMemberExpressionPropertyWord]));
    case ast::SyntaxKind::IndexExpression:
      return placeName(tree, ast::NodeId(syntax.payload.words[ast::kIndexExpressionObjectWord]));
    default:
      return "place"_zc;
  }
}

}  // namespace

bool isDereferenceWrite(const ast::Tree& tree, ast::NodeId assignment) {
  const auto& syntax = tree.node(assignment);
  const auto operation =
      static_cast<ast::AssignmentOperatorKind>(syntax.payload.words[ast::kAssignmentExprOpWord]);
  if (operation != ast::AssignmentOperatorKind::Assign &&
      primitiveCompoundOperation(operation) == zc::none) {
    return false;
  }
  const ast::NodeId target(syntax.payload.words[ast::kAssignmentExprLhsWord]);
  if (!tree.contains(target)) return false;
  if (isDereference(tree, target)) return true;
  const auto& place = tree.node(target);
  if (place.kind != ast::SyntaxKind::MemberExpression ||
      static_cast<ast::MemberAccessKind>(place.payload.words[ast::kMemberExpressionAccessWord]) !=
          ast::MemberAccessKind::Dot) {
    return false;
  }
  const ast::NodeId object(place.payload.words[ast::kMemberExpressionObjectWord]);
  return isDereference(tree, object) ||
         (tree.contains(object) && tree.node(object).kind == ast::SyntaxKind::IdentExpr);
}

bool isBorrowOperand(const ast::Tree& tree, ast::NodeId node) {
  const auto parent = tree.parentOf(node);
  if (!tree.contains(parent) || tree.node(parent).kind != ast::SyntaxKind::UnaryExpression) {
    return false;
  }
  const auto operation = static_cast<ast::UnaryOperatorKind>(
      tree.node(parent).payload.words[ast::kUnaryExpressionOpWord]);
  return operation == ast::UnaryOperatorKind::Ref || operation == ast::UnaryOperatorKind::RefMut;
}

CheckOutcome BodyCheckingContext::rejectImmutablePlace(const BodyProductionSite& site,
                                                       ast::NodeId place) {
  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
    ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, owner)) {
      return BodyCheckingResult(attachRecoveryLedger(
          rejectCannotMutateImmutableVariable(
              site, ordinal,
              identity::SemanticIdentifier::fromSource(placeName(syntaxTree, place))),
          input, factStoreBrands));
    }
  }
  return rejectUnsupported(site);
}

CheckOutcome BodyCheckingContext::checkReferenceDereference(const BodyProductionSite& site,
                                                            TypeHint& producedType) {
  const auto source = unaryOperand(syntaxTree, site.node);
  const auto sourceType = referenceSourceType(input, source, nodeTypes.asPtr());
  if (sourceType == zc::none) return rejectUnsupported(site);
  const auto type = ZC_ASSERT_NONNULL(sourceType);
  const auto shape = dereferenceShape(input, type);
  if (shape == zc::none) {
    ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
      ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, owner)) {
        return BodyCheckingResult(attachRecoveryLedger(
            rejectDereferenceNonReference(site, ordinal, type), input, factStoreBrands));
      }
    }
    return rejectUnsupported(site);
  }
  const auto& indirection = ZC_ASSERT_NONNULL(shape);
  producedType = indirection.place.type;
  if (indirection.isRawPointer) {
    // A raw carrier cannot establish an origin for a safe reference.
    ZC_IF_SOME(pointee, lookupTypeData(input, indirection.place.type)) {
      if (pointee.is<ReferenceTypeData>()) return rejectUnsupported(site);
    }
    const auto enclosing = syntaxTree.enclosingUnsafeBlock(site.node);
    unsafeOperations.add(checked::UnsafeOperationFactMap::Entry{
        site.node,
        checked::UnsafeScopeFact{site.node, checked::UnsafeOperation::RawDereference,
                                 enclosing ? zc::Maybe<ast::NodeId>(enclosing) : zc::none,
                                 static_cast<bool>(enclosing)},
        zc::Array<uint8_t>()});
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkBorrow(const BodyProductionSite& site,
                                              TypeHint& producedType) {
  const auto source = unaryOperand(syntaxTree, site.node);
  if (!syntaxTree.contains(source) ||
      borrowCrossesRawDereference(input, source, nodeTypes.asPtr())) {
    return rejectUnsupported(site);
  }
  const auto operation = static_cast<ast::UnaryOperatorKind>(
      syntaxTree.node(site.node).payload.words[ast::kUnaryExpressionOpWord]);
  const bool mutableBorrow = operation == ast::UnaryOperatorKind::RefMut;
  const auto root = placeRootNode(syntaxTree, source);
  if (syntaxTree.contains(root) && syntaxTree.node(root).kind == ast::SyntaxKind::IdentExpr) {
    bool isConstant = isConstantOwnerLocal(input.boundModule, root);
    if (!isConstant) {
      ZC_IF_SOME(definition, resolvedDefinition(input.boundModule.bindings(), root)) {
        auto record = input.identities.definition(definition);
        if (record != zc::none) {
          ZC_IF_SOME(entry, record) {
            isConstant = entry.record().kind() == identity::DefinitionKind::Constant;
          }
        }
      }
    }
    if (isConstant) {
      auto name = identity::SemanticIdentifier::fromSource(syntaxTree.ident(
          ast::IdentId(syntaxTree.node(root).payload.words[ast::kIdentExprNameWord])));
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, owner)) {
          return BodyCheckingResult(
              attachRecoveryLedger(rejectConstantAddressUnavailable(site, ordinal, zc::mv(name)),
                                   input, factStoreBrands));
        }
      }
      return rejectUnsupported(site);
    }
  }
  zc::Maybe<BorrowPlace> shape;
  if (isDereference(syntaxTree, source)) {
    shape = referenceReborrowShape(input, source, nodeTypes.asPtr());
  } else if (syntaxTree.node(source).kind == ast::SyntaxKind::IdentExpr) {
    shape = localBorrowShape(input, source, nodeTypes.asPtr());
    if (shape == zc::none) shape = moduleBorrowShape(input, source, nodeTypes.asPtr());
  } else {
    ZC_IF_SOME(place, factEntry(places.asPtr(), source)) {
      shape = BorrowPlace{place.value.type, place.value.mutablePlace};
    }
  }
  if (shape == zc::none) return rejectUnsupported(site);
  const auto& place = ZC_ASSERT_NONNULL(shape);
  if (mutableBorrow && !place.writable) return rejectImmutablePlace(site, source);
  if (!mutableBorrow && input.crateTaskCapable && syntaxTree.contains(root) &&
      syntaxTree.node(root).kind == ast::SyntaxKind::IdentExpr) {
    ZC_IF_SOME(definition, resolvedDefinition(input.boundModule.bindings(), root)) {
      if (auto rejection = checkImmutableModuleSyncAccess(input, site, definition, factStoreBrands);
          rejection != zc::none) {
        return zc::mv(ZC_ASSERT_NONNULL(rejection));
      }
    }
  }
  producedType = internTypeData(
      input, type::semantic::TypeData(ReferenceTypeData{
                 mutableBorrow ? Mutability::Mutable : Mutability::Const, place.type}));
  return {};
}

CheckOutcome BodyCheckingContext::checkDereferenceWrite(const BodyProductionSite& site,
                                                        TypeHint& producedType) {
  const ast::NodeId target(syntaxTree.node(site.node).payload.words[ast::kAssignmentExprLhsWord]);
  if (isDereference(syntaxTree, target)) {
    ZC_IF_SOME(type, typeOf(unaryOperand(syntaxTree, target))) {
      ZC_IF_SOME(indirection, dereferenceShape(input, type)) {
        if (!indirection.place.writable) return rejectImmutablePlace(site, target);
        producedType = indirection.place.type;
        return {};
      }
    }
    return rejectUnsupported(site);
  }
  ZC_IF_SOME(place, factEntry(places.asPtr(), target)) {
    if (place.value.root.variant().is<checked::DereferencePlaceRoot>()) {
      if (!place.value.mutablePlace) return rejectImmutablePlace(site, target);
      producedType = place.value.type;
      return {};
    }
  }
  return rejectUnsupported(site);
}

CheckOutcome BodyCheckingContext::checkDereferencedField(const BodyProductionSite& site,
                                                         TypeHint& producedType) {
  const auto& member = syntaxTree.node(site.node);
  const auto& payload = member.payload.words;
  if (static_cast<ast::MemberAccessKind>(payload[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return rejectUnsupported(site);
  }
  const ast::NodeId object(payload[ast::kMemberExpressionObjectWord]);
  const bool explicitDereference = isDereference(syntaxTree, object);
  const auto source = explicitDereference ? unaryOperand(syntaxTree, object) : object;
  const auto sourceType = typeOf(source);
  if (sourceType == zc::none) return rejectUnsupported(site);
  const auto indirect = dereferenceShape(input, ZC_ASSERT_NONNULL(sourceType));
  if (indirect == zc::none || (!explicitDereference && ZC_ASSERT_NONNULL(indirect).isRawPointer)) {
    return rejectUnsupported(site);
  }
  const auto& receiver = ZC_ASSERT_NONNULL(indirect).place;
  const auto receiverType = receiver.type;
  auto type = lookupTypeData(input, receiverType);
  if (type == zc::none || !ZC_ASSERT_NONNULL(type).is<type::semantic::NominalTypeData>()) {
    return rejectUnsupported(site);
  }
  const auto name = syntaxTree.ident(ast::IdentId(payload[ast::kMemberExpressionPropertyWord]));
  const auto field = nominalFieldShape(
      input, ZC_ASSERT_NONNULL(type).get<type::semantic::NominalTypeData>(), name);
  if (field == zc::none) return rejectUnsupported(site);
  const auto& value = ZC_ASSERT_NONNULL(field);
  if (ZC_ASSERT_NONNULL(indirect).isRawPointer) {
    ZC_IF_SOME(fieldType, lookupTypeData(input, value.type)) {
      if (fieldType.is<ReferenceTypeData>()) return rejectUnsupported(site);
    }
  }
  producedType = value.type;
  members.add(checked::MemberFactMap::Entry{
      site.node,
      checked::CheckedMemberFact{site.node, receiverType, value.definition, value.type, zc::none},
      zc::Array<uint8_t>()});
  zc::Vector<checked::PlaceProjection> projections;
  projections.add(checked::PlaceProjection(checked::FieldProjection{value.definition}));
  places.add(checked::PlaceFactMap::Entry{
      site.node,
      checked::CheckedPlaceFact{
          site.node, checked::PlaceRoot(checked::DereferencePlaceRoot{source}), zc::mv(projections),
          value.type, receiver.writable && value.mutableField, false},
      zc::Array<uint8_t>()});
  return {};
}

}  // namespace zomlang::compiler::checker::body::detail
