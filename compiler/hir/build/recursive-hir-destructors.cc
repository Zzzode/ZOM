// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/build/recursive-hir-builder.h"
#include "compiler/hir/hir-graph.h"
#include "compiler/identity/key/definition-key.h"

namespace zomlang::compiler::hir::detail {

HirBuildContext::CapturedDropTypes HirBuildContext::capturedDropTypes() const {
  using type::semantic::FixedArrayTypeData;
  using type::semantic::NominalTypeData;
  using type::semantic::TupleTypeData;
  zc::Vector<identity::SemanticTypeId> pending;
  for (const auto& entry : facts.captures().entries()) {
    if (entry.value.mode == checker::checked::CaptureMode::Move)
      pending.add(entry.value.capturedType);
  }
  CapturedDropTypes result;
  zc::HashSet<identity::SemanticTypeId> seen;
  while (!pending.empty()) {
    const auto type = pending.back();
    pending.removeLast();
    if (seen.contains(type)) continue;
    seen.insert(type);
    ZC_IF_SOME(tuple, hirType<TupleTypeData>(checkedTypes, type)) {
      for (const auto element : tuple.elements) pending.add(element);
      continue;
    }
    ZC_IF_SOME(array, hirType<FixedArrayTypeData>(checkedTypes, type)) {
      pending.add(array.element);
      continue;
    }
    const auto nominal = hirType<NominalTypeData>(checkedTypes, type);
    if (nominal == zc::none) continue;
    const auto& subject = ZC_ASSERT_NONNULL(nominal);
    ZC_IF_SOME(selected, result.find(subject.definition)) {
      if (selected != type) selected = {};
    } else {
      result.insert(subject.definition, type);
    }
    const auto signature = lookupSignature(subject.definition);
    if (signature == zc::none) continue;
    const auto& record = ZC_ASSERT_NONNULL(signature).payload.variant();
    if (!record.is<checker::signature::NominalSignature>()) continue;
    const auto& declaration = record.get<checker::signature::NominalSignature>();
    if (!declaration.genericParameters.empty()) continue;
    for (const auto field : declaration.fields) {
      ZC_IF_SOME(member, lookupSignature(field)) {
        const auto& payload = member.payload.variant();
        if (payload.is<checker::signature::ValueSignature>())
          pending.add(payload.get<checker::signature::ValueSignature>().type);
      }
    }
    for (const auto variant : declaration.variants) {
      ZC_IF_SOME(member, lookupSignature(variant)) {
        const auto& payload = member.payload.variant();
        if (payload.is<checker::signature::EnumVariantSignature>()) {
          for (const auto type : payload.get<checker::signature::EnumVariantSignature>().payload)
            pending.add(type);
        }
      }
    }
  }
  return result;
}

zc::Maybe<identity::SemanticTypeId> HirBuildContext::capturedDropSelf(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    const CapturedDropTypes& types) const {
  if (types.size() == 0) return zc::none;
  const auto owners = definition.record.owners();
  for (size_t index = owners.size(); index > 0; --index) {
    ZC_IF_SOME(key, owners[index - 1].definitionKey()) {
      ZC_IF_SOME(owner, bound.definitions().namedDefinition(key)) {
        ZC_IF_SOME(type, types.find(owner)) { return type; }
      }
      break;
    }
  }
  return zc::none;
}

zc::Maybe<HirParameter> HirBuildContext::capturedDestructorReceiver(
    const binder::MaterializedDefinitionInventoryEntry& definition,
    identity::SemanticTypeId selfType) {
  if (!selfType.isValid()) return zc::none;
  auto reference = semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Mutable, selfType}));
  if (!reference.is<type::semantic::CanonicalTypeData>()) return zc::none;
  const auto interned =
      semanticTypes.intern(zc::mv(reference).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  const auto receiver = identity::CallableParameterIdentityRecord::from(
      definition.key.clone(), identity::CallableParameterPosition::receiver());
  return HirParameter{identity::CallableParameterKey::compute(receiver),
                      interned.get<type::SemanticTypeInterned>().id,
                      compactSpan(definition.source)};
}

bool HirBuildContext::RecursiveBodyBuilder::isDestructorReceiver(ast::NodeId source) const {
  return function.receiver != zc::none && tree.contains(source) &&
         tree.node(source).kind == ast::SyntaxKind::ThisExpr &&
         tree.node(function.sourceNode).kind == ast::SyntaxKind::DestructorDecl;
}

}  // namespace zomlang::compiler::hir::detail
