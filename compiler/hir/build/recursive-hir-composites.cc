// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/checker/inference/checked-facts.h"
#include "compiler/hir/build/recursive-hir-builder.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::hir::detail {

bool HirBuildContext::RecursiveBodyBuilder::tupleBindings(ast::NodeId pattern,
                                                          ast::NodeId initializer,
                                                          bool mutableBinding,
                                                          StatementList& statements) {
  if (!tree.contains(initializer) || tree.node(initializer).kind != ast::SyntaxKind::TupleLiteral ||
      checked.coercions().entryFor(initializer) != zc::none) {
    return false;
  }
  const auto& patternWords = tree.node(pattern).payload.words;
  const auto& initializerWords = tree.node(initializer).payload.words;
  const ast::NodeList patterns{patternWords[ast::kTuplePatternPatsFirstWord],
                               patternWords[ast::kTuplePatternPatsSizeWord]};
  const ast::NodeList elements{initializerWords[ast::kTupleLiteralElemsFirstWord],
                               initializerWords[ast::kTupleLiteralElemsSizeWord]};
  if (!tree.contains(patterns) || !tree.contains(elements) || patterns.size != elements.size) {
    return false;
  }
  const auto& moved = ZC_ASSERT_NONNULL(context.recursiveBodyIndex).moveCapturedBindings;
  for (size_t index = 0; index < patterns.size; ++index) {
    const auto binding = tree.list(patterns)[index];
    const auto value = tree.list(elements)[index];
    if (tree.node(binding).kind != ast::SyntaxKind::IdentifierPattern ||
        checked.coercions().entryFor(value) != zc::none) {
      return false;
    }
    const auto authority = ownerLocalBindingForPattern(context.bound.definitions(), binding, tree);
    const auto type = nodeType(value);
    if (authority == zc::none || !supportsValueType(type, value)) return false;
    const auto node = output.allocNode(binding);
    const auto lowered = expression(value);
    if (!lowered.isValid()) return false;
    const auto local = hirLocalId(nextLocal++);
    const auto key = ZC_ASSERT_NONNULL(authority);
    locals.insert(key.index(), Local{local, type, mutableBinding});
    output.add(HirLocalBinding{node,
                               local,
                               type,
                               lowered,
                               span(binding),
                               span(value),
                               {},
                               mutableBinding,
                               key.belongsTo(context.module) && moved.contains(key.index())});
    statements.add(node);
  }
  return true;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::tupleAggregate(ast::NodeId source,
                                                                identity::SemanticTypeId type) {
  const auto checked = this->checked.aggregates().entryFor(source);
  const auto tuple = hirType<type::semantic::TupleTypeData>(context.checkedTypes, type);
  if (checked == zc::none || tuple == zc::none) return {};
  const auto& aggregate = ZC_ASSERT_NONNULL(checked).value;
  const auto& expected = ZC_ASSERT_NONNULL(tuple).elements;
  if (!aggregate.kind.variant().is<checker::checked::TupleAggregate>() ||
      aggregate.resultType != type || aggregate.elements.size() != expected.size()) {
    return {};
  }
  const auto node = output.allocNode(source);
  zc::Vector<HirNodeId> elements(expected.size());
  for (const auto& element : aggregate.elements) {
    const auto index = elements.size();
    if (element.index != index || element.field != zc::none || element.adjustment != zc::none ||
        element.sourceType != expected[index] || element.destinationType != expected[index] ||
        nodeType(element.sourceNode) != expected[index]) {
      return {};
    }
    const auto value = expression(element.sourceNode);
    if (!value.isValid()) return {};
    elements.add(value);
  }
  output.add(HirTupleAggregateExpression{node, type, zc::mv(elements), span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::tupleProjection(ast::NodeId source,
                                                                 identity::SemanticTypeId type) {
  const auto place = checked.places().entryFor(source);
  const auto receiver = child(source, ast::kIndexExpressionObjectWord);
  const auto tupleType = nodeType(receiver);
  const auto tuple = hirType<type::semantic::TupleTypeData>(context.checkedTypes, tupleType);
  if (place == zc::none || tuple == zc::none || !supportsValueType(type, source)) return {};
  const auto& fact = ZC_ASSERT_NONNULL(place).value;
  if (fact.type != type || fact.projections.empty()) return {};
  const auto& projection = fact.projections.back().variant();
  if (!projection.is<checker::checked::TupleIndexProjection>()) return {};
  const auto index = projection.get<checker::checked::TupleIndexProjection>().index;
  const auto& elements = ZC_ASSERT_NONNULL(tuple).elements;
  if (index >= elements.size() || elements[index] != type) return {};
  const auto node = output.allocNode(source);
  const auto object = expression(receiver);
  if (!object.isValid()) return {};
  output.add(HirTupleProjectionExpression{node, object, index, tupleType, type, span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::enumConstruction(ast::NodeId source,
                                                                  identity::SemanticTypeId type) {
  if (type::semantic::containsOpenType(context.checkedTypes, type)) return {};
  const auto entry = checked.aggregates().entryFor(source);
  const auto tag = checked.literals().entryFor(source);
  if (entry == zc::none || tag == zc::none) return {};
  const auto& aggregate = ZC_ASSERT_NONNULL(entry).value;
  const auto& tagLiteral = ZC_ASSERT_NONNULL(tag).value;
  const auto& kind = aggregate.kind.variant();
  if (aggregate.resultType != type || !kind.is<checker::checked::NominalAggregate>() ||
      aggregate.elements.size() < 2 || !isI32SemanticType(context.checkedTypes, tagLiteral.type)) {
    return {};
  }
  const auto definition = kind.get<checker::checked::NominalAggregate>().definition;
  const auto& tagElement = aggregate.elements[0];
  const auto owner = context.lookupSignature(definition);
  const auto subject = hirType<type::semantic::NominalTypeData>(context.checkedTypes, type);
  if (owner == zc::none || subject == zc::none ||
      ZC_ASSERT_NONNULL(subject).definition != definition ||
      ZC_ASSERT_NONNULL(owner).definitionKind != identity::DefinitionKind::Enum ||
      tagElement.field == zc::none || tagElement.index != 0 || tagElement.sourceNode != source ||
      tagElement.sourceType != tagLiteral.type || tagElement.destinationType != tagLiteral.type ||
      tagElement.adjustment != zc::none) {
    return {};
  }
  const auto variant = ZC_ASSERT_NONNULL(tagElement.field);
  const auto signature = context.lookupSignature(variant);
  if (signature == zc::none) return {};
  const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
  if (!payload.is<checker::signature::EnumVariantSignature>()) return {};
  const auto& expected = payload.get<checker::signature::EnumVariantSignature>().payload;
  if (expected.size() + 1 != aggregate.elements.size()) return {};
  const auto& nominal = ZC_ASSERT_NONNULL(owner).payload.variant();
  if (!nominal.is<checker::signature::NominalSignature>()) return {};
  zc::Vector<type::semantic::TypeSubstitution> substitutions;
  if (!checker::signature::nominalTypeSubstitutions(
          context.registries, definition, nominal.get<checker::signature::NominalSignature>(),
          ZC_ASSERT_NONNULL(subject), substitutions)) {
    return {};
  }

  const auto node = output.allocNode(source);
  zc::Vector<HirEvaluatedAggregateElement> elements(expected.size());
  for (const auto& element : aggregate.elements.asPtr().slice(1, aggregate.elements.size())) {
    const auto expectedType = element.destinationType;
    if (element.index != elements.size() + 1 || element.field != definition ||
        element.adjustment != zc::none || element.sourceType != expectedType ||
        nodeType(element.sourceNode) != expectedType ||
        type::semantic::findSubstitutedType(context.checkedTypes, expected[elements.size()],
                                            substitutions.asPtr()) != expectedType) {
      return {};
    }
    const auto value = expression(element.sourceNode);
    if (!value.isValid()) return {};
    elements.add(
        HirEvaluatedAggregateElement{definition, expectedType, value, span(element.sourceNode)});
  }
  output.add(HirEnumConstructionExpression{node, definition, variant, type, zc::mv(elements),
                                           tagLiteral.type, tagLiteral.literal.clone(),
                                           span(source)});
  return node;
}

HirNodeId HirBuildContext::RecursiveBodyBuilder::enumValue(ast::NodeId source,
                                                           identity::SemanticTypeId type) {
  const auto nominal = hirType<type::semantic::NominalTypeData>(context.checkedTypes, type);
  const auto tag = checked.literals().entryFor(source);
  if (nominal == zc::none || tag == zc::none || ZC_ASSERT_NONNULL(tag).value.type != type ||
      type::semantic::containsOpenType(context.checkedTypes, type))
    return {};
  const auto definition = ZC_ASSERT_NONNULL(nominal).definition;
  if (!hasDefinitionKind(definition, identity::DefinitionKind::Enum)) return {};
  const auto signature = context.lookupSignature(definition);
  if (signature == zc::none) return {};
  const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
  if (!payload.is<checker::signature::NominalSignature>()) return {};
  if (payload.get<checker::signature::NominalSignature>().genericParameters.size() !=
      ZC_ASSERT_NONNULL(nominal).arguments.size()) {
    return {};
  }
  const auto name =
      tree.ident(ast::IdentId(tree.node(source).payload.words[ast::kMemberExpressionPropertyWord]));
  for (const auto variant : payload.get<checker::signature::NominalSignature>().variants) {
    const auto record = context.registries.definition(variant);
    if (record == zc::none || ZC_ASSERT_NONNULL(record).record().name() != name) continue;
    const auto tagType = primitive(type::semantic::PrimitiveKind::I32);
    if (!tagType.isValid()) return {};
    const auto node = output.allocNode(source);
    output.add(HirEnumConstructionExpression{node,
                                             definition,
                                             variant,
                                             type,
                                             {},
                                             tagType,
                                             ZC_ASSERT_NONNULL(tag).value.literal.clone(),
                                             span(source)});
    return node;
  }
  return {};
}

}  // namespace zomlang::compiler::hir::detail
