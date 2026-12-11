// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/hir/hir-graph.h"
#include "compiler/hir/hir-node-table.h"
#include "compiler/type/type-substitution.h"
#include "zc/core/map.h"

namespace zomlang::compiler::hir::detail {

zc::Maybe<uint32_t> verifyHirCompositeSignatures(
    const HirNodeTable& table, zc::ArrayPtr<const checker::signature::SemanticSignature> local,
    zc::ArrayPtr<const checker::signature::SemanticSignature> visible,
    const type::SemanticTypeStore& types,
    zc::ArrayPtr<const checker::signature::SemanticSignature> support) {
  if (table.enumConstructions().size() == 0 && table.functionAddresses().size() == 0)
    return zc::none;
  zc::HashMap<identity::DefId, const checker::signature::SemanticSignature&> signatures;
  for (const auto& signature : local) signatures.insert(signature.definition, signature);
  const auto addVisible = [&](zc::ArrayPtr<const checker::signature::SemanticSignature> records) {
    for (const auto& signature : records) {
      if (signatures.find(signature.definition) == zc::none)
        signatures.insert(signature.definition, signature);
    }
  };
  addVisible(visible);
  addVisible(support);
  for (const auto& address : table.functionAddresses()) {
    const auto signature = signatures.find(address.function);
    const auto function = hirType<type::semantic::FunctionTypeData>(types, address.functionType);
    if (signature == zc::none || function == zc::none) return address.node.ordinal();
    const auto& record = ZC_ASSERT_NONNULL(signature);
    const auto& payload = record.payload.variant();
    if ((record.definitionKind != identity::DefinitionKind::Function &&
         record.definitionKind != identity::DefinitionKind::Closure) ||
        !payload.is<checker::signature::CallableSignature>() ||
        !functionValueMatches(ZC_ASSERT_NONNULL(function),
                              payload.get<checker::signature::CallableSignature>())) {
      return address.node.ordinal();
    }
  }
  for (const auto& constructor : table.enumConstructions()) {
    const auto enumeration = signatures.find(constructor.definition);
    const auto variant = signatures.find(constructor.variant);
    if (enumeration == zc::none || variant == zc::none) return constructor.node.ordinal();
    const auto& enumRecord = ZC_ASSERT_NONNULL(enumeration);
    const auto& variantRecord = ZC_ASSERT_NONNULL(variant);
    if (enumRecord.definitionKind != identity::DefinitionKind::Enum ||
        !enumRecord.payload.variant().is<checker::signature::NominalSignature>() ||
        variantRecord.definitionKind != identity::DefinitionKind::EnumVariant ||
        !variantRecord.payload.variant().is<checker::signature::EnumVariantSignature>()) {
      return constructor.node.ordinal();
    }
    const auto& nominal = enumRecord.payload.variant().get<checker::signature::NominalSignature>();
    const auto subject = hirType<type::semantic::NominalTypeData>(types, constructor.type);
    if (subject == zc::none || ZC_ASSERT_NONNULL(subject).definition != constructor.definition ||
        ZC_ASSERT_NONNULL(subject).arguments.size() != nominal.genericParameters.size()) {
      return constructor.node.ordinal();
    }
    zc::Vector<type::semantic::TypeSubstitution> substitutions(nominal.genericParameters.size());
    for (size_t index = 0; index < nominal.genericParameters.size(); ++index) {
      substitutions.add(
          type::semantic::TypeSubstitution{nominal.genericParameters[index].parameter.clone(),
                                           ZC_ASSERT_NONNULL(subject).arguments[index]});
    }
    bool declaresVariant = false;
    for (const auto owned : nominal.variants) declaresVariant |= owned == constructor.variant;
    if (!declaresVariant) return constructor.node.ordinal();
    const auto& signature =
        variantRecord.payload.variant().get<checker::signature::EnumVariantSignature>();
    const auto& expected = signature.discriminant.value;
    const auto tag = constructor.tag.integerValue();
    if (tag == zc::none || ZC_ASSERT_NONNULL(tag).sign != expected.sign ||
        ZC_ASSERT_NONNULL(tag).magnitude.asPtr() != expected.magnitude.asPtr() ||
        constructor.elements.size() != signature.payload.size()) {
      return constructor.node.ordinal();
    }
    for (size_t index = 0; index < constructor.elements.size(); ++index) {
      if (type::semantic::findSubstitutedType(types, signature.payload[index],
                                              substitutions.asPtr()) !=
          constructor.elements[index].type) {
        return constructor.node.ordinal();
      }
    }
  }
  return zc::none;
}

}  // namespace zomlang::compiler::hir::detail
