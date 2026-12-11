// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/build/hir-build-context.h"
#include "compiler/hir/hir-graph.h"

namespace zomlang::compiler::hir::detail {

namespace {

bool initializesTuplePattern(const ast::Tree& tree, ast::NodeId tuple) {
  auto parent = tree.parentOf(tuple);
  while (tree.contains(parent) && tree.node(parent).kind == ast::SyntaxKind::TupleLiteral) {
    tuple = parent;
    parent = tree.parentOf(tuple);
  }
  if (!tree.contains(parent) || tree.node(parent).kind != ast::SyntaxKind::VariableDeclarator) {
    return false;
  }
  const ast::NodeId pattern(tree.node(parent).payload.words[ast::kVariableDeclaratorPatternWord]);
  return tree.contains(pattern) && tree.node(pattern).kind == ast::SyntaxKind::TuplePattern;
}

bool usesKnownCallTarget(const ast::Tree& tree, const checker::checked::VerifiedCheckedFacts& facts,
                         ast::NodeId expression) {
  const auto parent = tree.parentOf(expression);
  if (!tree.contains(parent) || tree.node(parent).kind != ast::SyntaxKind::CallExpression)
    return false;
  // A verified spawn carries its checked entry definition on the task record.
  return ast::NodeId(tree.node(parent).payload.words[ast::kCallExpressionCalleeWord]) ==
             expression ||
         facts.taskSpawns().entryFor(parent) != zc::none;
}

bool hasOnlyLiteralPayload(const checker::checked::VerifiedCheckedFacts& facts,
                           const checker::checked::CheckedAggregateFact& aggregate) {
  for (const auto& element : aggregate.elements) {
    const auto literal = facts.literals().entryFor(element.sourceNode);
    if (literal == zc::none || ZC_ASSERT_NONNULL(literal).value.type != element.sourceType) {
      return false;
    }
  }
  return true;
}

bool returnsEvaluatedStruct(const ast::Tree& tree,
                            const checker::checked::VerifiedCheckedFacts& facts,
                            const checker::checked::CheckedAggregateFact& aggregate) {
  if (!tree.contains(aggregate.node) ||
      tree.node(aggregate.node).kind != ast::SyntaxKind::StructLiteralExpr ||
      facts.coercions().entryFor(aggregate.node) != zc::none) {
    return false;
  }
  const auto parent = tree.parentOf(aggregate.node);
  if (!tree.contains(parent) || tree.node(parent).kind != ast::SyntaxKind::ReturnStmt) {
    return false;
  }
  for (const auto& element : aggregate.elements) {
    if (element.adjustment != zc::none || element.sourceType != element.destinationType) {
      return false;
    }
  }
  return !hasOnlyLiteralPayload(facts, aggregate);
}

}  // namespace

zc::HashSet<identity::DefId> HirBuildContext::collectCompositeBodyOwners() {
  const auto& tree = bound.tree();
  const auto& definitions = bound.definitions();
  zc::HashSet<identity::DefId> owners;
  const auto addOwner = [&](ast::NodeId node) {
    ZC_IF_SOME(owner, enclosingExecutableDefinition(tree, definitions, node)) {
      owners.findOrCreate(owner, [&] { return owner; });
    }
  };
  const auto isStructuralComposite = [&](identity::SemanticTypeId type) {
    return hirType<type::semantic::TupleTypeData>(checkedTypes, type) != zc::none ||
           hirType<type::semantic::FunctionTypeData>(checkedTypes, type) != zc::none;
  };
  const auto isIntrinsic = [&](const checker::checked::CheckedCallEnvelope& call) {
    const auto& target = call.selected.variant();
    if (!target.is<checker::checked::DirectCallable>()) return false;
    ZC_IF_SOME(signature, lookupSignature(target.get<checker::checked::DirectCallable>().callee)) {
      const auto& payload = signature.payload.variant();
      return payload.is<checker::signature::CallableSignature>() &&
             payload.get<checker::signature::CallableSignature>().intrinsic != zc::none;
    }
    return false;
  };
  const auto enumHasPayload = [&](identity::DefId definition) {
    ZC_IF_SOME(signature, lookupSignature(definition)) {
      const auto& payload = signature.payload.variant();
      if (signature.definitionKind != identity::DefinitionKind::Enum ||
          !payload.is<checker::signature::NominalSignature>())
        return false;
      for (const auto variant : payload.get<checker::signature::NominalSignature>().variants) {
        ZC_IF_SOME(declaration, lookupSignature(variant)) {
          const auto& record = declaration.payload.variant();
          if (record.is<checker::signature::EnumVariantSignature>() &&
              !record.get<checker::signature::EnumVariantSignature>().payload.empty()) {
            return true;
          }
        }
      }
    }
    return false;
  };
  for (const auto& entry : facts.exhaustiveness().entries()) {
    if (tree.contains(entry.key) && tree.node(entry.key).kind == ast::SyntaxKind::MatchExpr) {
      addOwner(entry.key);
    }
  }
  for (const auto& entry : facts.aggregates().entries()) {
    const auto& aggregate = entry.value;
    const auto& kind = aggregate.kind.variant();
    if (kind.is<checker::checked::TupleAggregate>() && !initializesTuplePattern(tree, entry.key)) {
      addOwner(entry.key);
    } else if (kind.is<checker::checked::ArrayAggregate>() &&
               !hasOnlyLiteralPayload(facts, aggregate)) {
      addOwner(entry.key);
    } else if (kind.is<checker::checked::NominalAggregate>() &&
               isEnumConstructionCall(tree, entry.key)) {
      if (!hasOnlyLiteralPayload(facts, aggregate)) {
        addOwner(entry.key);
      } else if (isDeadErasedInitializer(tree, definitions, entry.key)) {
        deadEraseInitializers.add(entry.key);
      }
    } else if (kind.is<checker::checked::NominalAggregate>() &&
               returnsEvaluatedStruct(tree, facts, aggregate)) {
      addOwner(entry.key);
    }
  }
  for (const auto& entry : facts.places().entries()) {
    const auto& projections = entry.value.projections;
    if (!projections.empty() &&
        projections.back().variant().is<checker::checked::TupleIndexProjection>()) {
      addOwner(entry.key);
    }
  }
  for (const auto& entry : facts.literals().entries()) {
    if (!tree.contains(entry.key) || tree.node(entry.key).kind != ast::SyntaxKind::MemberExpression)
      continue;
    const auto access = static_cast<ast::MemberAccessKind>(
        tree.node(entry.key).payload.words[ast::kMemberExpressionAccessWord]);
    if (access != ast::MemberAccessKind::Qualified) continue;
    ZC_IF_SOME(nominal, hirType<type::semantic::NominalTypeData>(checkedTypes, entry.value.type)) {
      if (enumHasPayload(nominal.definition)) addOwner(entry.key);
    }
  }
  for (const auto& entry : facts.calls().entries()) {
    if (!tree.contains(entry.key) || tree.node(entry.key).kind != ast::SyntaxKind::CallExpression)
      continue;
    const auto& invocation = entry.value.invocation;
    if (isIntrinsic(invocation)) continue;
    if (invocation.selected.variant().is<checker::checked::IndirectCallable>() ||
        isStructuralComposite(invocation.resultType)) {
      addOwner(entry.key);
      continue;
    }
    for (const auto& argument : invocation.arguments) {
      if (isStructuralComposite(argument.sourceType)) {
        addOwner(entry.key);
        break;
      }
      if (!tree.contains(argument.sourceNode) ||
          tree.node(argument.sourceNode).kind != ast::SyntaxKind::CallExpression) {
        continue;
      }
      ZC_IF_SOME(nominal,
                 hirType<type::semantic::NominalTypeData>(checkedTypes, argument.sourceType)) {
        ZC_IF_SOME(record, registries.definition(nominal.definition)) {
          if (record.record().kind() == identity::DefinitionKind::Enum) {
            addOwner(entry.key);
            break;
          }
        }
      }
    }
  }
  for (const auto& entry : facts.nodeTypes().entries()) {
    if (!tree.contains(entry.key) || tree.node(entry.key).kind != ast::SyntaxKind::IdentExpr ||
        usesKnownCallTarget(tree, facts, entry.key) ||
        hirType<type::semantic::FunctionTypeData>(checkedTypes, entry.value) == zc::none) {
      continue;
    }
    ZC_IF_SOME(definition, resolvedDefinition(bound.bindings(), entry.key)) {
      ZC_IF_SOME(record, registries.definition(definition)) {
        if (record.record().kind() == identity::DefinitionKind::Function) addOwner(entry.key);
      }
    }
  }
  return owners;
}

}  // namespace zomlang::compiler::hir::detail
