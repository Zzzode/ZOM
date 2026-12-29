// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/ast/tuple-projection.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/hir/build/recursive-hir-builder.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/type/semantic-type-data.h"

namespace zomlang::compiler::hir::detail {

namespace {

using ast::SyntaxKind;
using checker::PrimitiveOperation;
using type::semantic::Mutability;

bool isDereference(const ast::Tree& tree, ast::NodeId node) {
  return tree.contains(node) && tree.node(node).kind == SyntaxKind::UnaryExpression &&
         static_cast<ast::UnaryOperatorKind>(
             tree.node(node).payload.words[ast::kUnaryExpressionOpWord]) ==
             ast::UnaryOperatorKind::Deref;
}

struct WriteParts final {
  ast::NodeId target;
  ast::NodeId value;
  zc::Maybe<PrimitiveOperation> operation;
};

zc::Maybe<WriteParts> writeParts(const ast::Node& syntax) {
  const auto& words = syntax.payload.words;
  switch (syntax.kind) {
    case SyntaxKind::AssignmentExpr: {
      const auto op = static_cast<ast::AssignmentOperatorKind>(words[ast::kAssignmentExprOpWord]);
      const auto operation = checker::primitiveCompoundOperation(op);
      if (op != ast::AssignmentOperatorKind::Assign && operation == zc::none) return zc::none;
      return WriteParts{ast::NodeId(words[ast::kAssignmentExprLhsWord]),
                        ast::NodeId(words[ast::kAssignmentExprRhsWord]), operation};
    }
    case SyntaxKind::UnaryExpression:
      switch (static_cast<ast::UnaryOperatorKind>(words[ast::kUnaryExpressionOpWord])) {
        case ast::UnaryOperatorKind::PreIncrement:
          return WriteParts{
              ast::NodeId(words[ast::kUnaryExpressionOperandWord]), {}, PrimitiveOperation::Add};
        case ast::UnaryOperatorKind::PreDecrement:
          return WriteParts{
              ast::NodeId(words[ast::kUnaryExpressionOperandWord]), {}, PrimitiveOperation::Sub};
        default:
          return zc::none;
      }
    case SyntaxKind::PostfixExpression:
      switch (static_cast<ast::PostfixOperatorKind>(words[ast::kPostfixExpressionOpWord])) {
        case ast::PostfixOperatorKind::Increment:
          return WriteParts{
              ast::NodeId(words[ast::kPostfixExpressionOperandWord]), {}, PrimitiveOperation::Add};
        case ast::PostfixOperatorKind::Decrement:
          return WriteParts{
              ast::NodeId(words[ast::kPostfixExpressionOperandWord]), {}, PrimitiveOperation::Sub};
        default:
          return zc::none;
      }
    default:
      return zc::none;
  }
}

}  // namespace

zc::Maybe<HirBuildContext::RecursiveBodyBuilder::Local>
HirBuildContext::RecursiveBodyBuilder::local(binder::OwnerLocalBindingId binding) const {
  ZC_IF_SOME(value, locals.find(binding.index())) { return value; }
  return zc::none;
}

zc::Maybe<const HirParameter&> HirBuildContext::RecursiveBodyBuilder::parameter(
    identity::CallableParameterId id) const {
  ZC_IF_SOME(authority, context.registries.callableParameter(id)) {
    ZC_IF_SOME(receiver, function.receiver) {
      if (receiver.key == authority.key()) return receiver;
    }
    for (const auto& parameter : function.parameters) {
      if (parameter.key == authority.key()) return parameter;
    }
  }
  return zc::none;
}

zc::Maybe<HirBuildContext::RecursiveBodyBuilder::ModuleBinding>
HirBuildContext::RecursiveBodyBuilder::moduleBinding(identity::DefId definition) const {
  auto entry = context.registries.definition(definition);
  if (entry == zc::none) return zc::none;
  identity::DefinitionKind kind = identity::DefinitionKind::Local;
  bool local = false;
  ZC_IF_SOME(value, entry) {
    const auto& record = value.record();
    kind = record.kind();
    if (kind != identity::DefinitionKind::Constant && kind != identity::DefinitionKind::Static) {
      return zc::none;
    }
    auto module = context.registries.module(context.module);
    if (module == zc::none) return zc::none;
    ZC_IF_SOME(moduleValue, module) {
      auto recordKey = record.module().encode();
      auto ownKey = moduleValue.key().encode();
      local = recordKey.asPtr() == ownKey.asPtr();
    }
  }
  auto signature = context.lookupSignature(definition);
  if (signature == zc::none) return zc::none;
  const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
  if (!payload.is<checker::signature::ValueSignature>()) return zc::none;
  const auto& valueSignature = payload.get<checker::signature::ValueSignature>();
  if (!valueSignature.type.isValid()) return zc::none;
  zc::Maybe<checker::checked::CanonicalConstValue> constant;
  if (kind == identity::DefinitionKind::Constant) {
    if (valueSignature.mutability != type::semantic::Mutability::Const) return zc::none;
    if (local) {
      auto fact = context.facts.constants().entryFor(definition);
      if (fact == zc::none) return zc::none;
      const auto& evaluated = ZC_ASSERT_NONNULL(fact).value;
      if (evaluated.type != valueSignature.type) return zc::none;
      constant = evaluated.value.clone();
    } else {
      if (valueSignature.constantValue == zc::none) return zc::none;
      constant = ZC_ASSERT_NONNULL(valueSignature.constantValue).clone();
    }
  } else {
    if (valueSignature.mutability != type::semantic::Mutability::Const || !local) return zc::none;
  }
  return ModuleBinding{definition, valueSignature.type, kind, valueSignature.mutability,
                       local,      zc::mv(constant)};
}

zc::Maybe<HirBuildContext::RecursiveBodyBuilder::ModuleBinding>
HirBuildContext::RecursiveBodyBuilder::moduleBindingAt(ast::NodeId source) const {
  if (!tree.contains(source) || tree.node(source).kind != SyntaxKind::IdentExpr) return zc::none;
  auto definition = resolvedDefinition(bindingsMetadata, source);
  if (definition == zc::none) return zc::none;
  return moduleBinding(ZC_ASSERT_NONNULL(definition));
}

zc::Maybe<checker::checked::CanonicalConstValue>
HirBuildContext::RecursiveBodyBuilder::projectedConstant(ast::NodeId source,
                                                         identity::SemanticTypeId type) const {
  if (!tree.contains(source) || !type.isValid()) return zc::none;
  const auto kind = tree.node(source).kind;
  if (kind == SyntaxKind::IdentExpr) {
    if (nodeType(source) != type) return zc::none;
    auto binding = moduleBindingAt(source);
    if (binding == zc::none) return zc::none;
    const auto& value = ZC_ASSERT_NONNULL(binding);
    if (value.kind != identity::DefinitionKind::Constant || value.type != type ||
        value.constant == zc::none) {
      return zc::none;
    }
    return ZC_ASSERT_NONNULL(value.constant).clone();
  }
  if (kind == SyntaxKind::MemberExpression) {
    const auto member = checked.members().entryFor(source);
    if (member == zc::none) return zc::none;
    const auto& field = ZC_ASSERT_NONNULL(member).value;
    if (field.memberType != type || field.adjustment != zc::none) return zc::none;
    const auto object = child(source, ast::kMemberExpressionObjectWord);
    if (!tree.contains(object) || nodeType(object) != field.receiverType) return zc::none;
    auto objectValue = projectedConstant(object, field.receiverType);
    if (objectValue == zc::none) return zc::none;
    auto entry = context.registries.definition(field.member);
    if (entry == zc::none) return zc::none;
    zc::StringPtr fieldName;
    ZC_IF_SOME(value, entry) {
      if (value.record().kind() != identity::DefinitionKind::Field) return zc::none;
      fieldName = value.record().name();
    }
    const auto fields = ZC_ASSERT_NONNULL(objectValue).objectFields();
    if (fields == zc::none) return zc::none;
    zc::Maybe<checker::checked::CanonicalConstValue> match;
    for (const auto& candidate : ZC_ASSERT_NONNULL(fields)) {
      if (candidate.name.text() != fieldName) continue;
      if (match != zc::none) return zc::none;
      match = candidate.value.clone();
    }
    return match;
  }
  if (kind == SyntaxKind::IndexExpression) {
    const auto checkedIndex = checked.indexes().entryFor(source);
    if (checkedIndex == zc::none) return zc::none;
    const auto& index = ZC_ASSERT_NONNULL(checkedIndex).value;
    if (index.elementType != type) return zc::none;
    const auto object = child(source, ast::kIndexExpressionObjectWord);
    if (!tree.contains(object) || nodeType(object) != index.collectionType) return zc::none;
    const auto lookup = context.checkedTypes.get(index.collectionType);
    if (!lookup.is<type::SemanticTypeLookup>() ||
        !lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::FixedArrayTypeData>()) {
      return zc::none;
    }
    auto objectValue = projectedConstant(object, index.collectionType);
    if (objectValue == zc::none) return zc::none;
    const auto indexNode = child(source, ast::kIndexExpressionIndexWord);
    const auto literal = checked.literals().entryFor(indexNode);
    if (literal == zc::none) return zc::none;
    const auto& fact = ZC_ASSERT_NONNULL(literal).value;
    if (fact.type != index.indexType) return zc::none;
    auto integer = fact.literal.integerValue();
    if (integer == zc::none) return zc::none;
    const auto& value = ZC_ASSERT_NONNULL(integer);
    if (value.sign == checker::signature::IntegerSign::Negative ||
        value.magnitude.size() > sizeof(uint64_t)) {
      return zc::none;
    }
    uint64_t position = 0;
    for (const auto byte : value.magnitude) position = (position << 8) | byte;
    const auto elements = ZC_ASSERT_NONNULL(objectValue).elements();
    if (elements == zc::none) return zc::none;
    if (position >= ZC_ASSERT_NONNULL(elements).size()) return zc::none;
    return ZC_ASSERT_NONNULL(elements)[position].clone();
  }
  return zc::none;
}

bool HirBuildContext::RecursiveBodyBuilder::placeRootsAtGlobal(HirNodeId node) const {
  if (!node.isValid()) return false;
  if (output.nodeTable().globalReferences(node) != zc::none) return true;
  ZC_IF_SOME(field, output.nodeTable().fieldProjections(node)) {
    return placeRootsAtGlobal(field.object);
  }
  ZC_IF_SOME(index, output.nodeTable().indexProjections(node)) {
    return placeRootsAtGlobal(index.object);
  }
  return false;
}

zc::Maybe<HirBuildContext::RecursiveBodyBuilder::Place>
HirBuildContext::RecursiveBodyBuilder::place(ast::NodeId source) const {
  if (!tree.contains(source)) return zc::none;
  const auto type = nodeType(source);
  if (!type.isValid()) return zc::none;
  const auto kind = tree.node(source).kind;

  if (kind == SyntaxKind::IdentExpr) {
    ZC_IF_SOME(binding, resolvedOwnerLocal(bindingsMetadata, source)) {
      const auto storage = local(binding);
      if (storage != zc::none && ZC_ASSERT_NONNULL(storage).type == type) {
        return Place{storage, zc::none, zc::none, {}, type, type};
      }
      const auto parameter = closureParameter(binding);
      if (parameter != zc::none && ZC_ASSERT_NONNULL(parameter).type == type) {
        return Place{zc::none, parameter, zc::none, {}, type, type};
      }
    }
    ZC_IF_SOME(id, resolvedCallableParameter(bindingsMetadata, source)) {
      const auto storage = parameter(id);
      if (storage != zc::none && ZC_ASSERT_NONNULL(storage).type == type) {
        return Place{zc::none, storage, zc::none, {}, type, type};
      }
    }
    return zc::none;
  }
  if (kind == SyntaxKind::ThisExpr) {
    ZC_IF_SOME(receiver, function.receiver) {
      if (receiver.type != type) return zc::none;
      if (isDestructorReceiver(source)) {
        return Place{zc::none, receiver, zc::none, {}, type, type};
      }
      for (const auto& binding : bindingsMetadata.thisBindings()) {
        if (binding.expression != source) continue;
        const auto storage = parameter(binding.binding.receiverParameter);
        if (storage != zc::none && ZC_ASSERT_NONNULL(storage).key == receiver.key) {
          return Place{zc::none, storage, zc::none, {}, type, type};
        }
      }
    }
    return zc::none;
  }
  if (kind != SyntaxKind::MemberExpression && kind != SyntaxKind::IndexExpression) return zc::none;
  const auto object =
      child(source, kind == SyntaxKind::MemberExpression ? ast::kMemberExpressionObjectWord
                                                         : ast::kIndexExpressionObjectWord);
  if (!tree.contains(object) || (tree.node(object).kind != SyntaxKind::IdentExpr &&
                                 tree.node(object).kind != SyntaxKind::ThisExpr))
    return zc::none;
  auto root = place(object);
  if (root == zc::none) return zc::none;
  auto& projection = ZC_ASSERT_NONNULL(root);
  if (kind == SyntaxKind::MemberExpression) {
    const auto member = checked.members().entryFor(source);
    if (member == zc::none) return zc::none;
    const auto& field = ZC_ASSERT_NONNULL(member).value;
    if (field.memberType != type || field.adjustment != zc::none ||
        !supportsValueType(type, source)) {
      return zc::none;
    }
    if (projection.type != field.receiverType && tree.node(object).kind != SyntaxKind::ThisExpr)
      return zc::none;
    projection.field = field.member;
    projection.baseType = field.receiverType;
  } else {
    const auto checkedIndex = checked.indexes().entryFor(source);
    if (checkedIndex == zc::none || projection.local == zc::none) return zc::none;
    const auto& index = ZC_ASSERT_NONNULL(checkedIndex).value;
    const auto lookup = context.checkedTypes.get(index.collectionType);
    if (index.elementType != type || index.collectionType != projection.baseType ||
        !lookup.is<type::SemanticTypeLookup>() ||
        !lookup.get<type::SemanticTypeLookup>().data().is<type::semantic::FixedArrayTypeData>() ||
        !supportsValueType(type, source)) {
      return zc::none;
    }
    projection.index = child(source, ast::kIndexExpressionIndexWord);
    if (nodeType(projection.index) != index.indexType) return zc::none;
  }
  projection.type = type;
  return root;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::readPlace(ast::NodeId source, const Place& place,
                                                           HirNodeId loweredIndex) {
  const auto node = output.allocNode(source);
  const auto sourceSpan = span(source);
  constexpr auto category = HirValueCategory::Place;
  ZC_IF_SOME(local, place.local) {
    ZC_IF_SOME(member, place.field) {
      output.add(HirLocalFieldProjectionExpression{node, local.id, member, place.baseType,
                                                   place.type, category, sourceSpan});
    } else if (place.index) {
      const auto index = loweredIndex.isValid() ? loweredIndex : expression(place.index);
      if (!index.isValid()) return {};
      output.add(
          HirLocalIndexExpression{node, local.id, index, place.baseType, place.type, sourceSpan});
    } else {
      output.add(HirLocalReferenceExpression{node, local.id, place.type, category, sourceSpan});
    }
    return node;
  }
  ZC_IF_SOME(parameter, place.parameter) {
    ZC_IF_SOME(member, place.field) {
      output.add(HirParameterFieldProjectionExpression{node, parameter.key.clone(), place.baseType,
                                                       member, place.type, category, sourceSpan});
    } else {
      output.add(HirParameterReferenceExpression{node, parameter.key.clone(), place.type, category,
                                                 sourceSpan});
    }
    return node;
  }
  return {};
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::placeExpression(ast::NodeId source) {
  ZC_IF_SOME(reference, place(source)) { return readPlace(source, reference); }
  const auto type = nodeType(source);
  if (!tree.contains(source) || !supportsValueType(type, source)) return {};
  if (tree.node(source).kind == SyntaxKind::IdentExpr) {
    ZC_IF_SOME(binding, moduleBindingAt(source)) {
      if (binding.kind == identity::DefinitionKind::Constant) return {};
      if (binding.kind == identity::DefinitionKind::Static &&
          binding.mutability == type::semantic::Mutability::Const && binding.local &&
          binding.type == type) {
        const auto node = output.allocNode(source);
        output.add(HirGlobalReferenceExpression{node, binding.definition, type,
                                                HirValueCategory::Place, span(source)});
        return node;
      }
      return {};
    }
    ZC_IF_SOME(target, closureBindingTarget(source)) { return capturePlace(source, target); }
  }
  if (isDereference(tree, source)) {
    return dereference(source, child(source, ast::kUnaryExpressionOperandWord), type);
  }
  if (environment != zc::none && ast::tupleProjectionIndex(tree, source)) {
    return tupleProjection(source, type);
  }
  return projectedPlace(source, type);
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::borrow(ast::NodeId source,
                                                        identity::SemanticTypeId type,
                                                        Mutability mutability) {
  const auto operand = child(source, ast::kUnaryExpressionOperandWord);
  const auto sourceType = nodeType(operand);
  const auto reference = hirIndirection(context.checkedTypes, type);
  if (reference == zc::none || ZC_ASSERT_NONNULL(reference).isRawPointer ||
      ZC_ASSERT_NONNULL(reference).pointee != sourceType ||
      ZC_ASSERT_NONNULL(reference).mutability != mutability)
    return {};
  const auto node = output.allocNode(source);
  const auto target = placeExpression(operand);
  if (!target.isValid()) return {};
  if (mutability == Mutability::Mutable && placeRootsAtGlobal(target)) return {};
  output.add(HirBorrowExpression{node, target, sourceType, type, mutability, span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::dereference(ast::NodeId source,
                                                             ast::NodeId operand,
                                                             identity::SemanticTypeId type) {
  const auto sourceType = nodeType(operand);
  const auto indirection = hirIndirection(context.checkedTypes, sourceType);
  if (indirection == zc::none || ZC_ASSERT_NONNULL(indirection).pointee != type) return {};
  const auto node = output.allocNode(source);
  const auto pointer = expression(operand);
  if (!pointer.isValid()) return {};
  output.add(HirDereferenceExpression{node, pointer, sourceType, type,
                                      ZC_ASSERT_NONNULL(indirection).isRawPointer, span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::projectedPlace(ast::NodeId source,
                                                                identity::SemanticTypeId type) {
  switch (tree.node(source).kind) {
    case SyntaxKind::MemberExpression: {
      const auto member = checked.members().entryFor(source);
      if (member == zc::none) return {};
      const auto& field = ZC_ASSERT_NONNULL(member).value;
      if (field.memberType != type || field.adjustment != zc::none ||
          !supportsValueType(type, source)) {
        return {};
      }
      const auto object = child(source, ast::kMemberExpressionObjectWord);
      const auto node = output.allocNode(source);
      const auto lowered = nodeType(object) == field.receiverType
                               ? placeExpression(object)
                               : dereference(object, object, field.receiverType);
      if (!lowered.isValid()) return {};
      output.add(HirFieldProjectionExpression{node, lowered, field.member, field.receiverType, type,
                                              span(source)});
      return node;
    }
    case SyntaxKind::IndexExpression: {
      const auto checkedIndex = checked.indexes().entryFor(source);
      if (checkedIndex == zc::none) return {};
      const auto& fact = ZC_ASSERT_NONNULL(checkedIndex).value;
      const auto object = child(source, ast::kIndexExpressionObjectWord);
      const auto subscript = child(source, ast::kIndexExpressionIndexWord);
      const auto collection = context.checkedTypes.get(fact.collectionType);
      if (fact.elementType != type || nodeType(object) != fact.collectionType ||
          nodeType(subscript) != fact.indexType || !collection.is<type::SemanticTypeLookup>() ||
          !collection.get<type::SemanticTypeLookup>()
               .data()
               .is<type::semantic::FixedArrayTypeData>() ||
          !supportsValueType(type, source)) {
        return {};
      }
      const auto node = output.allocNode(source);
      const auto lowered = placeExpression(object);
      if (!lowered.isValid()) return {};
      const auto index = expression(subscript);
      if (!index.isValid()) return {};
      output.add(HirIndexProjectionExpression{node, lowered, index, fact.collectionType, type,
                                              span(source)});
      return node;
    }
    default:
      return {};
  }
}

zc::Maybe<HirBuildContext::RecursiveBodyBuilder::IndirectWriteTarget>
HirBuildContext::RecursiveBodyBuilder::indirectWriteTarget(ast::NodeId source) const {
  auto address = source;
  auto pointee = nodeType(source);
  zc::Maybe<identity::DefId> field;
  if (tree.node(source).kind == SyntaxKind::MemberExpression) {
    const auto member = checked.members().entryFor(source);
    if (member == zc::none || ZC_ASSERT_NONNULL(member).value.adjustment != zc::none)
      return zc::none;
    const auto& projection = ZC_ASSERT_NONNULL(member).value;
    if (projection.memberType != pointee) return zc::none;
    address = child(source, ast::kMemberExpressionObjectWord);
    pointee = projection.receiverType;
    field = projection.member;
  }
  if (isDereference(tree, address)) {
    address = child(address, ast::kUnaryExpressionOperandWord);
  } else if (field == zc::none) {
    return zc::none;
  }
  ZC_IF_SOME(indirection, hirIndirection(context.checkedTypes, nodeType(address))) {
    if (indirection.pointee == pointee && indirection.mutability == Mutability::Mutable) {
      return IndirectWriteTarget{address, field, pointee, indirection.isRawPointer};
    }
  }
  return zc::none;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::temporaryReference(const Local& temporary,
                                                                    ir::CompactSpan sourceSpan) {
  const auto node = output.allocNode({});
  output.add(HirLocalReferenceExpression{node, temporary.id, temporary.type,
                                         HirValueCategory::Place, sourceSpan});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::updateValue(ast::NodeId source,
                                                             identity::SemanticTypeId type) {
  const auto parts = writeParts(tree.node(source));
  if (parts == zc::none) return {};
  const auto target = ZC_ASSERT_NONNULL(parts).target;
  if (!tree.contains(target) || tree.node(target).kind != SyntaxKind::IdentExpr ||
      type != nodeType(target)) {
    return {};
  }
  const auto sourceSpan = span(source);
  const auto scope = output.allocNode(source);
  StatementList statements;
  zc::Maybe<Local> previous;
  if (tree.node(source).kind == SyntaxKind::PostfixExpression) {
    const auto declaration = output.allocNode({});
    const auto value = expression(target);
    if (!value.isValid()) return {};
    const auto id = hirLocalId(nextLocal++);
    output.add(HirLocalBinding{declaration, id, type, value, sourceSpan, span(target)});
    previous = Local{id, type, false};
    statements.add(declaration);
  }
  const auto assignment = write(source);
  if (!assignment.isValid()) return {};
  statements.add(assignment);
  const auto value = previous != zc::none
                         ? temporaryReference(ZC_ASSERT_NONNULL(previous), sourceSpan)
                         : expression(target);
  if (!value.isValid()) return {};
  output.add(HirScopeExpression{scope, zc::mv(statements), value, type, sourceSpan});
  return scope;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::write(ast::NodeId source) {
  const auto parts = writeParts(tree.node(source));
  if (parts == zc::none) return {};
  const auto& write = ZC_ASSERT_NONNULL(parts);
  const auto target = place(write.target);
  const auto indirect = target == zc::none ? indirectWriteTarget(write.target) : zc::none;
  const bool generic = target == zc::none && indirect == zc::none;
  if (generic && !mutableCapture(write.target)) return {};
  const auto type = nodeType(write.target);
  auto writeKind = HirLocalWriteKind::Overwrite;
  ZC_IF_SOME(destination, target) {
    if (destination.local != zc::none) {
      const auto& local = ZC_ASSERT_NONNULL(destination.local);
      if (!local.mutableBinding) {
        if (destination.field != zc::none || destination.index || write.operation != zc::none ||
            !local.declarator || child(local.declarator, ast::kVariableDeclaratorInitWord)) {
          return {};
        }
        writeKind = HirLocalWriteKind::Initialize;
      } else if (local.declarator && !child(local.declarator, ast::kVariableDeclaratorInitWord) &&
                 !destination.index && write.operation == zc::none) {
        const auto ordinal = local.id.ordinal();
        const bool written = writtenLocals.contains(ordinal);
        ZC_IF_SOME(field, destination.field) {
          auto& fields = writtenFields.findOrCreate(
              ordinal, [ordinal] { return decltype(writtenFields)::Entry{ordinal, {}}; });
          if (!written && !fields.contains(field) && loopDepth == 0) {
            writeKind = HirLocalWriteKind::Initialize;
          }
          fields.findOrCreate(field, [field] { return field; });
        } else {
          if (!written && writtenFields.find(ordinal) == zc::none && loopDepth == 0) {
            writeKind = HirLocalWriteKind::Initialize;
          }
          if (!written) writtenLocals.insert(ordinal);
        }
      }
    } else if (destination.parameter == zc::none || destination.field == zc::none) {
      return {};
    }
  }
  ZC_IF_SOME(checkedPlace, checked.places().entryFor(write.target)) {
    if ((!checkedPlace.value.mutablePlace && writeKind != HirLocalWriteKind::Initialize) ||
        checkedPlace.value.type != type) {
      return {};
    }
  }
  if (write.value && nodeType(write.value) != type) return {};
  ZC_IF_SOME(operation, write.operation) {
    const auto kind = primitiveKindOf(context.checkedTypes, type);
    if (kind == zc::none ||
        !checker::primitiveBinaryOperationAdmits(operation, ZC_ASSERT_NONNULL(kind))) {
      return {};
    }
  }

  zc::Maybe<Local> indexCache;
  const auto subscriptSource = target == zc::none ? ast::NodeId{} : ZC_ASSERT_NONNULL(target).index;
  const auto indexSpan = subscriptSource ? span(subscriptSource) : span(source);
  HirNodeId scope;
  StatementList statements;
  if (subscriptSource && write.operation != zc::none) {
    // The read and the write designate the same place. Evaluate its subscript
    // before either operation so a subscript call executes exactly once.
    scope = output.allocNode({});
    const auto declaration = output.allocNode({});
    const auto localId = hirLocalId(nextLocal++);
    const auto value = expression(subscriptSource);
    if (!value.isValid()) return {};
    const auto indexType = nodeType(subscriptSource);
    indexCache = Local{localId, indexType, false};
    output.add(HirLocalBinding{declaration, localId, indexType, value, indexSpan, indexSpan});
    statements.add(declaration);
  }

  const auto node = output.allocNode(source);
  const auto destinationPlace = generic ? placeExpression(write.target) : HirNodeId{};
  if (generic && !destinationPlace.isValid()) return {};
  HirNodeId index;
  if (subscriptSource) {
    index = indexCache != zc::none ? temporaryReference(ZC_ASSERT_NONNULL(indexCache), indexSpan)
                                   : expression(subscriptSource);
    if (!index.isValid()) return {};
  }
  HirNodeId address;
  identity::SemanticTypeId addressType;
  ZC_IF_SOME(destination, indirect) {
    addressType = nodeType(destination.operand);
    address = expression(destination.operand);
    if (!address.isValid()) return {};
  }

  HirNodeId value;
  auto valueSpan = write.value ? span(write.value) : span(source);
  ZC_IF_SOME(operation, write.operation) {
    const auto binary = output.allocNode({});
    const auto subscript = indexCache != zc::none
                               ? temporaryReference(ZC_ASSERT_NONNULL(indexCache), indexSpan)
                               : HirNodeId{};
    HirNodeId left;
    ZC_IF_SOME(destination, indirect) {
      const auto dereferenced = output.allocNode(write.target);
      const auto targetSpan = span(write.target);
      output.add(HirDereferenceExpression{dereferenced, address, addressType, destination.pointee,
                                          destination.isRawPointer, targetSpan});
      left = dereferenced;
      ZC_IF_SOME(field, destination.field) {
        left = output.allocNode(write.target);
        output.add(HirFieldProjectionExpression{left, dereferenced, field, destination.pointee,
                                                type, targetSpan});
      }
    } else if (generic) {
      left = destinationPlace;
    } else {
      left = readPlace(write.target, ZC_ASSERT_NONNULL(target), subscript);
    }
    if (!left.isValid()) return {};
    HirNodeId right;
    if (write.value) {
      right = expression(write.value);
    } else {
      auto magnitude = zc::heapArray<uint8_t>(1);
      magnitude[0] = 1;
      right = constant({}, type,
                       checker::checked::CanonicalConstValue::integer(
                           {checker::signature::IntegerSign::NonNegative, zc::mv(magnitude)}),
                       valueSpan);
    }
    if (!right.isValid()) return {};
    valueSpan = span(source);
    output.add(HirPrimitiveBinaryExpression{binary, left, right, type, type,
                                            HirValueCategory::Value, operation, valueSpan, false,
                                            !write.value, static_cast<bool>(write.value)});
    value = binary;
  } else {
    value = expression(write.value);
    if (!value.isValid()) return {};
  }

  ZC_IF_SOME(destination, indirect) {
    output.add(HirDereferenceWriteStatement{
        node, address, destination.field, addressType, type, value, destination.isRawPointer,
        span(source), valueSpan,
        span(destination.field != zc::none ? child(write.target, ast::kMemberExpressionObjectWord)
                                           : write.target)});
    return node;
  }
  if (generic) {
    output.add(
        HirPlaceWriteStatement{node, destinationPlace, type, value, span(source), valueSpan});
    return node;
  }
  const auto& destination = ZC_ASSERT_NONNULL(target);
  ZC_IF_SOME(local, destination.local) {
    output.add(HirLocalWriteStatement{node, local.id, destination.field, type, value, writeKind,
                                      span(source), valueSpan, index});
  } else {
    output.add(HirParameterFieldWriteStatement{
        node, ZC_ASSERT_NONNULL(destination.parameter).key.clone(), destination.baseType,
        ZC_ASSERT_NONNULL(destination.field), type, value, span(source), valueSpan});
  }
  if (!scope.isValid()) return node;
  statements.add(node);
  output.add(HirScopeStatement{scope, zc::mv(statements), span(source)});
  return scope;
}

}  // namespace zomlang::compiler::hir::detail
