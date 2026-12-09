// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and limitations under
// the License.

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/sort.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::signature::detail {

namespace {

using namespace type::semantic;

TypeKeyPattern semanticTypeToPattern(
    const type::SemanticTypeStore& store, identity::SemanticTypeId typeId,
    zc::ArrayPtr<const identity::GenericParameterKey> activeGenericKeys, bool lexicalTypeScope,
    const CheckerIdentityAuthority& identities) {
  const auto convert = [&](identity::SemanticTypeId child) {
    return semanticTypeToPattern(store, child, activeGenericKeys, lexicalTypeScope, identities);
  };
  const auto sequence = [&](zc::ArrayPtr<const identity::SemanticTypeId> children) {
    zc::Vector<TypeKeyPattern> patterns(children.size());
    for (const auto child : children) { patterns.add(convert(child)); }
    return patterns;
  };
  const auto canonicalSet = [&](zc::ArrayPtr<const identity::SemanticTypeId> children) {
    auto sorted = sortSetPatterns(sequence(children), identities);
    return zc::mv(ZC_ASSERT_NONNULL(sorted));
  };

  const auto lookup = store.get(typeId);
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  switch (data.tag()) {
    case TypeDataTag::Primitive:
      return TypeKeyPattern::primitive(data.get<PrimitiveTypeData>().kind);
    case TypeDataTag::Tuple:
      return TypeKeyPattern::tuple(sequence(data.get<TupleTypeData>().elements.asPtr()));
    case TypeDataTag::Object: {
      const auto& object = data.get<ObjectTypeData>();
      zc::Vector<PatternObjectField> fields(object.fields.size());
      for (const auto& field : object.fields) {
        fields.add(PatternObjectField{field.name.clone(), convert(field.type), field.mutability,
                                      field.presence});
      }
      return TypeKeyPattern::object(zc::mv(fields));
    }
    case TypeDataTag::DynamicArray:
      return TypeKeyPattern::dynamicArray(convert(data.get<DynamicArrayTypeData>().element));
    case TypeDataTag::Slice:
      return TypeKeyPattern::slice(convert(data.get<SliceTypeData>().element));
    case TypeDataTag::FixedArray: {
      const auto& array = data.get<FixedArrayTypeData>();
      return TypeKeyPattern::fixedArray(convert(array.element), array.length);
    }
    case TypeDataTag::Function: {
      const auto& function = data.get<FunctionTypeData>();
      zc::Maybe<TypeKeyPattern> raises;
      ZC_IF_SOME(type, function.raises) { raises = convert(type); }
      return TypeKeyPattern::function(PatternFunctionType{
          sequence(function.parameters.asPtr()), convert(function.success), zc::mv(raises)});
    }
    case TypeDataTag::Nominal: {
      const auto& nominal = data.get<NominalTypeData>();
      return TypeKeyPattern::nominal(nominal.definition, sequence(nominal.arguments.asPtr()));
    }
    case TypeDataTag::TypeParameter: {
      const auto& key = data.get<TypeParameterTypeData>().parameter;
      if (!lexicalTypeScope) {
        for (size_t index = 0; index < activeGenericKeys.size(); ++index) {
          if (key == activeGenericKeys[index]) {
            return TypeKeyPattern::parameter(static_cast<uint32_t>(index));
          }
        }
      }
      return TypeKeyPattern::typeParameter(key.clone());
    }
    case TypeDataTag::Union:
      return TypeKeyPattern::unionOf(canonicalSet(data.get<UnionTypeData>().alternatives.asPtr()));
    case TypeDataTag::Intersection:
      return TypeKeyPattern::intersection(
          canonicalSet(data.get<IntersectionTypeData>().conjuncts.asPtr()));
    case TypeDataTag::Reference: {
      const auto& reference = data.get<ReferenceTypeData>();
      return TypeKeyPattern::reference(reference.mutability, convert(reference.referent));
    }
    case TypeDataTag::RawPointer: {
      const auto& pointer = data.get<RawPointerTypeData>();
      return TypeKeyPattern::rawPointer(pointer.mutability, convert(pointer.pointee));
    }
    case TypeDataTag::Existential: {
      const auto& existential = data.get<ExistentialTypeData>();
      const auto interfacePattern = [&](const ExistentialInterfaceData& interface) {
        return PatternExistentialInterface{interface.definition,
                                           sequence(interface.arguments.asPtr())};
      };
      struct KeyedInterface final {
        PatternExistentialInterface pattern;
        TypeKeyPatternKey key;
      };
      zc::Vector<KeyedInterface> ordered(existential.additionalInterfaces.size());
      for (const auto& interface : existential.additionalInterfaces) {
        auto pattern = interfacePattern(interface);
        zc::Vector<TypeKeyPattern> arguments(pattern.arguments.size());
        for (const auto& argument : pattern.arguments) { arguments.add(argument.clone()); }
        // The interface-bound key encodes the same definition and inline
        // arguments as an existential component, under a common prefix.
        auto key = SignatureFactsCanonicalCodec::makeTypeKeyPatternKey(
            TypeKeyPattern::interfaceBound(
                PatternInterfaceInstantiation{interface.definition, zc::mv(arguments)}),
            identities);
        ordered.add(KeyedInterface{zc::mv(pattern), zc::mv(ZC_ASSERT_NONNULL(key))});
      }
      basic::stableSort(ordered.asPtr(), [](const auto& left, const auto& right) {
        return lessBytes(left.key.bytes(), right.key.bytes());
      });
      zc::Vector<PatternExistentialInterface> additional(ordered.size());
      for (auto& interface : ordered) { additional.add(zc::mv(interface.pattern)); }
      zc::Vector<identity::DefId> markers(existential.markers.size());
      markers.addAll(existential.markers);
      zc::Vector<PatternAssociatedTypeBinding> bindings(existential.associatedBindings.size());
      for (const auto& binding : existential.associatedBindings) {
        bindings.add(PatternAssociatedTypeBinding{binding.associated, convert(binding.type)});
      }
      return TypeKeyPattern::existential(
          PatternExistentialType{interfacePattern(existential.principal), zc::mv(additional),
                                 zc::mv(markers), zc::mv(bindings)});
    }
    case TypeDataTag::InterfaceBound: {
      const auto& interface = data.get<InterfaceBoundTypeData>().interface;
      return TypeKeyPattern::interfaceBound(PatternInterfaceInstantiation{
          interface.interface, sequence(interface.arguments.asPtr())});
    }
    case TypeDataTag::InterfaceSelf:
      return TypeKeyPattern::interfaceSelf(data.get<InterfaceSelfTypeData>().interface);
  }
  ZC_UNREACHABLE
}

zc::Maybe<identity::SemanticTypeId> substituteAliasType(
    type::SemanticTypeStore& store, identity::SemanticTypeId type,
    zc::ArrayPtr<const TypeSubstitution> substitutions) {
  auto result = substituteType(store, type, substitutions);
  if (!result.is<identity::SemanticTypeId>()) return zc::none;
  return result.get<identity::SemanticTypeId>();
}

}  // namespace

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildAliasDefault(ast::NodeId node,
                                                                size_t precedingCount) {
  const auto parameters = genericParameters;
  genericParameters = parameters.first(precedingCount);
  ZC_DEFER(genericParameters = parameters);
  return build(node);
}

bool SourceTypeBuilder::checkAliasTypeArgumentCount(size_t actual, size_t required, size_t total,
                                                    ast::NodeId site) {
  if (actual >= required && actual <= total) return true;
  recordTypeArgumentCount(site, actual < required ? required : total, actual);
  return false;
}

zc::Maybe<zc::Vector<identity::SemanticTypeId>> SourceTypeBuilder::buildAliasArguments(
    const ast::NodeList& arguments) {
  zc::Vector<identity::SemanticTypeId> types(arguments.size);
  for (const auto argument : boundModule.tree().list(arguments)) {
    auto value = build(argument);
    if (value == zc::none) return zc::none;
    types.add(ZC_ASSERT_NONNULL(value).type);
  }
  return zc::mv(types);
}

zc::Maybe<identity::SemanticTypeId> SourceTypeBuilder::expandLocalAlias(
    identity::DefId definition, ast::NodeId alias, const ast::NodeList& arguments,
    ast::NodeId site) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(alias) || tree.node(alias).kind != ast::SyntaxKind::AliasDecl) return zc::none;
  const auto& inventory = boundModule.definitions();
  auto entry = materializedDefinition(inventory, definition);
  if (entry == zc::none) return zc::none;
  const auto parameters = inventory.genericParameters();
  zc::Vector<size_t> ordered;
  size_t required = 0;
  for (size_t index = 0; index < parameters.size(); ++index) {
    const auto& parameter = parameters[index];
    ZC_IF_SOME(owner, parameter.record.owner().definitionKey()) {
      if (owner != ZC_ASSERT_NONNULL(entry).key) continue;
      ordered.add(index);
      const ast::NodeId defaultNode(
          tree.node(parameter.node).payload.words[ast::kGenericTypeParamDefaultTyWord]);
      if (!tree.contains(defaultNode) && parameter.record.ordinal() >= required) {
        required = static_cast<size_t>(parameter.record.ordinal()) + 1;
      }
    }
  }
  if (!checkAliasTypeArgumentCount(arguments.size, required, ordered.size(), site)) {
    return zc::none;
  }
  for (const auto active : visitingAliases) {
    if (active != definition) continue;
    recordSourceFailure(SignatureSourceDiagnostic::RecursiveTypeAliasCycle, alias, {});
    return zc::none;
  }
  auto argumentTypes = buildAliasArguments(arguments);
  if (argumentTypes == zc::none) return zc::none;
  const auto& explicitTypes = ZC_ASSERT_NONNULL(argumentTypes);

  basic::stableSort(ordered.asPtr(), [&](size_t left, size_t right) {
    return parameters[left].record.ordinal() < parameters[right].record.ordinal();
  });
  zc::Vector<identity::GenericParameterId> aliasGenericIds(ordered.size());
  for (const auto index : ordered) { aliasGenericIds.add(parameters[index].parameter); }

  // Explicit arguments belong to the caller, including a finite nested use
  // such as Identity<Identity<i32>>. Only declaration syntax opens the alias.
  visitingAliases.add(definition);
  ZC_DEFER(visitingAliases.removeLast());
  SourceTypeBuilder aliasBuilder(boundModule, identities, semanticTypes, aliasGenericIds.asPtr(),
                                 sink, zc::none, zc::none, importedSignatures, false, markerShapes,
                                 localSignatures, visitingAliases, visitingProjections);
  zc::Vector<TypeSubstitution> substitutions(ordered.size());
  for (size_t index = 0; index < ordered.size(); ++index) {
    const auto& parameter = parameters[ordered[index]];
    auto key = materializedGenericParameterKey(identities, parameter);
    if (key == zc::none || parameter.record.ordinal() != index) return zc::none;
    if (index < explicitTypes.size()) {
      substitutions.add(TypeSubstitution{zc::mv(ZC_ASSERT_NONNULL(key)), explicitTypes[index]});
      continue;
    }
    const ast::NodeId defaultNode(
        tree.node(parameter.node).payload.words[ast::kGenericTypeParamDefaultTyWord]);
    auto built = aliasBuilder.buildAliasDefault(defaultNode, index);
    if (built == zc::none) return zc::none;
    auto type =
        substituteAliasType(semanticTypes, ZC_ASSERT_NONNULL(built).type, substitutions.asPtr());
    if (type == zc::none) return zc::none;
    substitutions.add(TypeSubstitution{zc::mv(ZC_ASSERT_NONNULL(key)), ZC_ASSERT_NONNULL(type)});
  }
  const ast::NodeId target(tree.node(alias).payload.words[ast::kAliasDeclTargetWord]);
  auto built = aliasBuilder.build(target);
  if (built == zc::none) return zc::none;
  return substituteAliasType(semanticTypes, ZC_ASSERT_NONNULL(built).type, substitutions.asPtr());
}

zc::Maybe<identity::SemanticTypeId> SourceTypeBuilder::expandImportedAlias(
    identity::DefId definition, const ast::NodeList& arguments, ast::NodeId site) {
  auto signature = importedTypeSignature(definition);
  if (signature == zc::none) return zc::none;
  const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
  if (!payload.is<TypeAliasSignature>()) return zc::none;

  const auto& alias = payload.get<TypeAliasSignature>();
  size_t required = 0;
  for (size_t index = 0; index < alias.genericParameters.size(); ++index) {
    if (alias.genericParameters[index].defaultType == zc::none) required = index + 1;
  }
  if (!checkAliasTypeArgumentCount(arguments.size, required, alias.genericParameters.size(),
                                   site)) {
    return zc::none;
  }
  auto argumentTypes = buildAliasArguments(arguments);
  if (argumentTypes == zc::none) return zc::none;
  const auto& explicitTypes = ZC_ASSERT_NONNULL(argumentTypes);

  zc::Vector<TypeSubstitution> substitutions(alias.genericParameters.size());
  for (size_t index = 0; index < alias.genericParameters.size(); ++index) {
    const auto& parameter = alias.genericParameters[index];
    if (index < explicitTypes.size()) {
      substitutions.add(TypeSubstitution{parameter.parameter.clone(), explicitTypes[index]});
      continue;
    }
    if (parameter.defaultType == zc::none) return zc::none;
    auto type = substituteAliasType(semanticTypes, ZC_ASSERT_NONNULL(parameter.defaultType),
                                    substitutions.asPtr());
    if (type == zc::none) return zc::none;
    substitutions.add(TypeSubstitution{parameter.parameter.clone(), ZC_ASSERT_NONNULL(type)});
  }
  return substituteAliasType(semanticTypes, alias.target, substitutions.asPtr());
}

bool SourceTypeBuilder::appendInterfaceDefaults(identity::DefId definition, ast::NodeId site,
                                                zc::Vector<identity::SemanticTypeId>& types,
                                                zc::Vector<TypeKeyPattern>& patterns) {
  const auto append = [&](size_t count, const auto& keyAt, const auto& defaultAt) {
    const auto explicitCount = types.size();
    zc::Vector<TypeSubstitution> substitutions(count);
    for (size_t index = 0; index < count; ++index) {
      auto key = keyAt(index);
      if (key == zc::none) return false;
      if (index < explicitCount) {
        substitutions.add(TypeSubstitution{zc::mv(ZC_ASSERT_NONNULL(key)), types[index]});
        continue;
      }
      auto defaultType = defaultAt(index);
      if (defaultType == zc::none) return false;
      auto type =
          substituteAliasType(semanticTypes, ZC_ASSERT_NONNULL(defaultType), substitutions.asPtr());
      if (type == zc::none) return false;
      auto pattern = patternForSemanticType(ZC_ASSERT_NONNULL(type));
      if (pattern == zc::none) return false;
      types.add(ZC_ASSERT_NONNULL(type));
      patterns.add(zc::mv(ZC_ASSERT_NONNULL(pattern)));
      substitutions.add(TypeSubstitution{zc::mv(ZC_ASSERT_NONNULL(key)), ZC_ASSERT_NONNULL(type)});
    }
    return true;
  };

  ZC_IF_SOME(local, localInterfaceParameters(definition)) {
    if (types.size() == local.size) return true;
    for (const auto active : visitingAliases) {
      if (active == definition) {
        recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, site,
                            {});
        return false;
      }
    }
    visitingAliases.add(definition);
    ZC_DEFER(visitingAliases.removeLast());
    const auto& tree = boundModule.tree();
    const auto parameters = tree.list(local);
    zc::Vector<identity::GenericParameterId> ids(parameters.size());
    for (const auto parameter : parameters) {
      auto id = boundModule.definitions().genericParameterAt(parameter);
      if (id == zc::none) return false;
      ids.add(ZC_ASSERT_NONNULL(id));
    }
    SourceTypeBuilder defaultBuilder(boundModule, identities, semanticTypes, ids.asPtr(), sink,
                                     zc::none, zc::none, importedSignatures, false, markerShapes,
                                     localSignatures, visitingAliases, visitingProjections);
    return append(
        parameters.size(),
        [&](size_t index) -> zc::Maybe<identity::GenericParameterKey> {
          ZC_IF_SOME(entry, identities.genericParameter(ids[index])) { return entry.key().clone(); }
          return zc::none;
        },
        [&](size_t index) -> zc::Maybe<identity::SemanticTypeId> {
          const ast::NodeId defaultNode(
              tree.node(parameters[index]).payload.words[ast::kGenericTypeParamDefaultTyWord]);
          ZC_IF_SOME(built, defaultBuilder.buildAliasDefault(defaultNode, index)) {
            return built.type;
          }
          return zc::none;
        });
  }

  ZC_IF_SOME(signature, importedTypeSignature(definition)) {
    const auto& payload = signature.payload.variant();
    if (payload.is<InterfaceSignature>()) {
      const auto& parameters = payload.get<InterfaceSignature>().genericParameters;
      if (types.size() == parameters.size()) return true;
      return append(
          parameters.size(),
          [&](size_t index) -> zc::Maybe<identity::GenericParameterKey> {
            return parameters[index].parameter.clone();
          },
          [&](size_t index) { return parameters[index].defaultType; });
    }
  }
  return true;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildAliasType(identity::DefId definition,
                                                             const ast::NodeList& arguments,
                                                             ast::NodeId site) {
  const auto local = localDefinitionNode(definition);
  const auto type = local == zc::none
                        ? expandImportedAlias(definition, arguments, site)
                        : expandLocalAlias(definition, ZC_ASSERT_NONNULL(local), arguments, site);
  if (type == zc::none) return zc::none;
  const auto substituted = ZC_ASSERT_NONNULL(type);
  auto pattern = patternForSemanticType(substituted);
  if (pattern == zc::none) return zc::none;
  return BuiltSourceType{substituted, zc::mv(ZC_ASSERT_NONNULL(pattern)), true};
}

zc::Maybe<TypeKeyPattern> SourceTypeBuilder::patternForSemanticType(
    identity::SemanticTypeId type) const {
  zc::Vector<identity::GenericParameterKey> activeKeys;
  if (!lexicalTypeScope) {
    for (const auto parameter : genericParameters) {
      auto entry = identities.genericParameter(parameter);
      if (entry == zc::none) return zc::none;
      activeKeys.add(ZC_ASSERT_NONNULL(entry).key().clone());
    }
  }
  return semanticTypeToPattern(semanticTypes, type, activeKeys.asPtr(), lexicalTypeScope,
                               identities);
}

}  // namespace zomlang::compiler::checker::signature::detail

namespace zomlang::compiler::checker::signature {

bool SignatureFactsCanonicalCodec::matchesClosedImplPattern(
    const ImplPatternKey& pattern, identity::SemanticTypeId self, identity::DefId interface,
    zc::ArrayPtr<const identity::SemanticTypeId> arguments,
    const type::SemanticTypeStore& semanticTypes, const CheckerIdentityAuthority& identities) {
  const auto isClosed = [&](identity::SemanticTypeId type) {
    return semanticTypes.get(type).is<type::SemanticTypeLookup>() &&
           !type::semantic::containsOpenType(semanticTypes, type);
  };
  if (!isClosed(self)) return false;
  zc::Vector<TypeKeyPattern> patterns(arguments.size());
  for (const auto argument : arguments) {
    if (!isClosed(argument)) return false;
    patterns.add(detail::semanticTypeToPattern(semanticTypes, argument, {}, false, identities));
  }
  const ImplPattern expected{
      PatternInterfaceInstantiation{interface, zc::mv(patterns)},
      detail::semanticTypeToPattern(semanticTypes, self, {}, false, identities)};
  ZC_IF_SOME(key, makeImplPatternKey(expected, identities)) {
    return key.bytes() == pattern.bytes();
  }
  return false;
}

}  // namespace zomlang::compiler::checker::signature
