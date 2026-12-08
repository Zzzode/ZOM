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
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/cross-module-facts.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"
#include "compiler/checker/facts/signature-type-pattern-internal.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::signature::detail {
namespace {

using namespace type::semantic;
using TypeId = identity::SemanticTypeId;

InterfaceInstantiation copyInterface(const InterfaceInstantiation& value) {
  zc::Vector<TypeId> arguments(value.arguments.size());
  arguments.addAll(value.arguments.asPtr());
  return {value.interface, zc::mv(arguments)};
}

bool sameInterface(const InterfaceInstantiation& left, const InterfaceInstantiation& right) {
  return left.interface == right.interface && left.arguments.size() == right.arguments.size() &&
         left.arguments.asPtr().startsWith(right.arguments.asPtr());
}

ast::NodeList memberList(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::ClassMemberList) return {};
  const auto& members = tree.node(node);
  return {members.payload.words[ast::kClassMemberListMembersFirstWord],
          members.payload.words[ast::kClassMemberListMembersSizeWord]};
}

ast::NodeList genericList(const ast::Tree& tree, ast::NodeId node) {
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::GenericParams) return {};
  const auto& parameters = tree.node(node);
  return {parameters.payload.words[ast::kGenericParamsParamsFirstWord],
          parameters.payload.words[ast::kGenericParamsParamsSizeWord]};
}

zc::Vector<identity::GenericParameterId> parameterIds(const CheckerBoundModuleView& module,
                                                      ast::NodeList parameters) {
  zc::Vector<identity::GenericParameterId> ids(parameters.size);
  for (const auto parameter : module.tree().list(parameters)) {
    ZC_IF_SOME(id, module.definitions().genericParameterAt(parameter)) { ids.add(id); }
  }
  return ids;
}

bool hasImplPredicates(const ast::Tree& tree, const ast::Node& impl) {
  if (impl.payload.words[ast::kStandaloneImplDeclIsUnsafeWord] != 0 ||
      tree.contains(ast::NodeId(impl.payload.words[ast::kStandaloneImplDeclWhereWord]))) {
    return true;
  }
  const auto parameters =
      genericList(tree, ast::NodeId(impl.payload.words[ast::kStandaloneImplDeclTypeParamsIdWord]));
  for (const auto node : tree.list(parameters)) {
    const auto& parameter = tree.node(node);
    if (parameter.kind != ast::SyntaxKind::GenericTypeParam ||
        tree.contains(ast::NodeId(parameter.payload.words[ast::kGenericTypeParamBoundsIdWord]))) {
      return true;
    }
  }
  return false;
}

struct ProjectionMember final {
  identity::DefId definition;
  InterfaceInstantiation interface;
};

struct ProjectionCandidate final {
  identity::DefId associated;
  InterfaceInstantiation interface;
  bool unsupported;
  ast::NodeId localBinding;
  zc::Maybe<TypeId> importedBinding;
  zc::Vector<TypeSubstitution> substitutions;
};

}  // namespace

class ProjectionResolver final {
public:
  ProjectionResolver(SourceTypeBuilder& builder, ast::NodeId site,
                     const identity::SemanticIdentifier& name, TypeId subject)
      : builder(builder), site(site), name(name), subject(subject) {}

  zc::Maybe<BuiltSourceType> resolve(zc::Maybe<InterfaceInstantiation> qualification);

private:
  zc::Maybe<identity::DefId> directMember(identity::DefId interface);
  bool isGeneric(identity::DefId associated);
  bool visibleInterface(identity::DefId interface) const;
  zc::Maybe<identity::DefId> interfaceNamedBy(const SemanticSignature& signature) const;
  void reportCycle();
  zc::Maybe<zc::Vector<InterfaceInstantiation>> parents(const InterfaceInstantiation& interface);
  zc::Vector<ProjectionMember> members(const InterfaceInstantiation& qualification);
  zc::Vector<ProjectionCandidate> candidates(zc::Maybe<const InterfaceInstantiation&> qualification,
                                             bool selectMember);
  void matchCandidate(const ImplPattern& pattern,
                      zc::ArrayPtr<const identity::GenericParameterKey> parameters,
                      zc::Maybe<const InterfaceInstantiation&> qualification, bool selectMember,
                      bool hasPredicates, ast::NodeId localImpl,
                      zc::Maybe<const ImplHead&> importedImpl,
                      zc::Vector<ProjectionCandidate>& result);
  zc::Maybe<TypeId> target(const ProjectionCandidate& candidate);
  zc::Maybe<TypeId> defaultType(const ProjectionCandidate& candidate);
  zc::Maybe<zc::Vector<TypeSubstitution>> interfaceSubstitutions(
      const InterfaceInstantiation& interface);
  zc::Maybe<TypeId> substitute(TypeId type, zc::ArrayPtr<const TypeSubstitution> substitutions,
                               zc::Maybe<InterfaceSelfSubstitution> interfaceSelf = zc::none);
  zc::Maybe<InterfaceInstantiation> substituteInterface(
      const InterfaceInstantiation& interface, zc::ArrayPtr<const TypeSubstitution> substitutions);
  zc::Maybe<identity::DefId> uniqueVisibleDeclaration();
  void missing(identity::DefId associated);
  void ambiguous(zc::ArrayPtr<const identity::DefId> associated);
  void unknown();
  void unsupported();

  bool match(const TypeKeyPattern& pattern, TypeId actual, zc::ArrayPtr<TypeId> bindings);
  bool matchAll(zc::ArrayPtr<const TypeKeyPattern> patterns, zc::ArrayPtr<const TypeId> actual,
                zc::ArrayPtr<TypeId> bindings);
  zc::Maybe<TypeId> materialize(const TypeKeyPattern& pattern, zc::ArrayPtr<const TypeId> bindings);
  zc::Maybe<zc::Vector<TypeId>> materializeAll(zc::ArrayPtr<const TypeKeyPattern> patterns,
                                               zc::ArrayPtr<const TypeId> bindings);

  bool matchExistential(const PatternExistentialType& pattern, const ExistentialTypeData& actual,
                        zc::ArrayPtr<TypeId> bindings);
  zc::Maybe<TypeId> materializeExistential(const PatternExistentialType& pattern,
                                           zc::ArrayPtr<const TypeId> bindings);
  zc::Maybe<TypeId> intern(TypeData&& data);
  bool authorizedResult(const TypeKeyPattern& pattern) const;

  SourceTypeBuilder& builder;
  ast::NodeId site;
  const identity::SemanticIdentifier& name;
  TypeId subject;
  bool cyclicHead = false;
};

bool ProjectionResolver::matchAll(zc::ArrayPtr<const TypeKeyPattern> patterns,
                                  zc::ArrayPtr<const TypeId> actual,
                                  zc::ArrayPtr<TypeId> bindings) {
  if (patterns.size() != actual.size()) return false;
  for (size_t i = 0; i < patterns.size(); ++i) {
    if (!match(patterns[i], actual[i], bindings)) return false;
  }
  return true;
}

bool ProjectionResolver::match(const TypeKeyPattern& pattern, TypeId actual,
                               zc::ArrayPtr<TypeId> bindings) {
  const auto& p = pattern.impl->value;
  if (p.is<PatternParameter>()) {
    const auto index = p.get<PatternParameter>().index;
    if (index >= bindings.size()) return false;
    auto& binding = bindings[index];
    if (!binding.isValid()) binding = actual;
    return binding == actual;
  }
  const auto lookup = builder.semanticTypes.get(actual);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& a = lookup.get<type::SemanticTypeLookup>().data();
  if (p.is<PatternPrimitive>()) {
    ZC_IF_SOME(kind, a.primitiveKind()) { return kind == p.get<PatternPrimitive>().kind; }
    return false;
  }
  if (p.is<PatternObject>() && a.is<ObjectTypeData>()) {
    const auto& left = p.get<PatternObject>().fields;
    const auto& right = a.get<ObjectTypeData>().fields;
    if (left.size() != right.size()) return false;
    for (size_t i = 0; i < left.size(); ++i) {
      if (left[i].name != right[i].name || left[i].mutability != right[i].mutability ||
          left[i].presence != right[i].presence || !match(left[i].type, right[i].type, bindings)) {
        return false;
      }
    }
    return true;
  }
  if (p.is<PatternFunction>() && a.is<FunctionTypeData>()) {
    const auto& left = p.get<PatternFunction>().function;
    const auto& right = a.get<FunctionTypeData>();
    if (!matchAll(left.parameters.asPtr(), right.parameters.asPtr(), bindings) ||
        !match(left.success, right.success, bindings)) {
      return false;
    }
    ZC_IF_SOME(raises, left.raises) {
      ZC_IF_SOME(actualRaises, right.raises) { return match(raises, actualRaises, bindings); }
      return false;
    }
    return right.raises == zc::none;
  }
  if (p.is<PatternExistential>() && a.is<ExistentialTypeData>()) {
    return matchExistential(p.get<PatternExistential>().existential, a.get<ExistentialTypeData>(),
                            bindings);
  }
  if (p.is<PatternNominal>() && a.is<NominalTypeData>()) {
    const auto& left = p.get<PatternNominal>();
    const auto& right = a.get<NominalTypeData>();
    return left.definition == right.definition &&
           matchAll(left.arguments.asPtr(), right.arguments.asPtr(), bindings);
  }
  if (p.is<PatternTuple>() && a.is<TupleTypeData>()) {
    return matchAll(p.get<PatternTuple>().elements.asPtr(), a.get<TupleTypeData>().elements.asPtr(),
                    bindings);
  }
  if (p.is<PatternReference>() && a.is<ReferenceTypeData>()) {
    const auto& left = p.get<PatternReference>();
    const auto& right = a.get<ReferenceTypeData>();
    return left.mutability == right.mutability && match(left.referent, right.referent, bindings);
  }
  if (p.is<PatternRawPointer>() && a.is<RawPointerTypeData>()) {
    const auto& left = p.get<PatternRawPointer>();
    const auto& right = a.get<RawPointerTypeData>();
    return left.mutability == right.mutability && match(left.pointee, right.pointee, bindings);
  }
  if (p.is<PatternDynamicArray>() && a.is<DynamicArrayTypeData>()) {
    return match(p.get<PatternDynamicArray>().element, a.get<DynamicArrayTypeData>().element,
                 bindings);
  }
  if (p.is<PatternSlice>() && a.is<SliceTypeData>()) {
    return match(p.get<PatternSlice>().element, a.get<SliceTypeData>().element, bindings);
  }
  if (p.is<PatternFixedArray>() && a.is<FixedArrayTypeData>()) {
    const auto& left = p.get<PatternFixedArray>();
    const auto& right = a.get<FixedArrayTypeData>();
    return left.length == right.length && match(left.element, right.element, bindings);
  }
  if (p.is<PatternInterfaceBound>() && a.is<InterfaceBoundTypeData>()) {
    const auto& left = p.get<PatternInterfaceBound>().interface;
    const auto& right = a.get<InterfaceBoundTypeData>().interface;
    return left.interface == right.interface &&
           matchAll(left.arguments.asPtr(), right.arguments.asPtr(), bindings);
  }
  // A closed pattern can be compared by its canonical type without inferring
  // parameter bindings from unordered components.
  ZC_IF_SOME(type, materialize(pattern, bindings)) { return type == actual; }
  return false;
}

bool ProjectionResolver::matchExistential(const PatternExistentialType& pattern,
                                          const ExistentialTypeData& actual,
                                          zc::ArrayPtr<TypeId> bindings) {
  if (pattern.principal.definition != actual.principal.definition ||
      pattern.additionalInterfaces.size() != actual.additionalInterfaces.size() ||
      pattern.markers.size() != actual.markers.size() ||
      !pattern.markers.asPtr().startsWith(actual.markers.asPtr()) ||
      pattern.associatedBindings.size() != actual.associatedBindings.size() ||
      !matchAll(pattern.principal.arguments.asPtr(), actual.principal.arguments.asPtr(),
                bindings)) {
    return false;
  }
  // Additional interfaces have closed arguments and can use a different
  // ordering in the pattern codec and the semantic type store.
  for (const auto& wanted : pattern.additionalInterfaces) {
    bool found = false;
    for (const auto& candidate : actual.additionalInterfaces) {
      if (wanted.definition == candidate.definition &&
          matchAll(wanted.arguments.asPtr(), candidate.arguments.asPtr(), bindings)) {
        found = true;
        break;
      }
    }
    if (!found) return false;
  }
  for (size_t i = 0; i < pattern.associatedBindings.size(); ++i) {
    if (pattern.associatedBindings[i].associated != actual.associatedBindings[i].associated ||
        !match(pattern.associatedBindings[i].type, actual.associatedBindings[i].type, bindings)) {
      return false;
    }
  }
  return true;
}

zc::Maybe<TypeId> ProjectionResolver::intern(TypeData&& data) {
  auto admitted = builder.semanticTypes.canonicalizeClosed(zc::mv(data));
  if (!admitted.is<CanonicalTypeData>()) return zc::none;
  auto interned = builder.semanticTypes.intern(zc::mv(admitted.get<CanonicalTypeData>()));
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return interned.get<type::SemanticTypeInterned>().id;
}

zc::Maybe<zc::Vector<TypeId>> ProjectionResolver::materializeAll(
    zc::ArrayPtr<const TypeKeyPattern> patterns, zc::ArrayPtr<const TypeId> bindings) {
  zc::Vector<TypeId> types(patterns.size());
  for (const auto& pattern : patterns) {
    ZC_IF_SOME(type, materialize(pattern, bindings)) {
      types.add(type);
    } else {
      return zc::none;
    }
  }
  return types;
}

zc::Maybe<TypeId> ProjectionResolver::materialize(const TypeKeyPattern& pattern,
                                                  zc::ArrayPtr<const TypeId> bindings) {
  const auto& p = pattern.impl->value;
  const auto unary = [&](const TypeKeyPattern& child, auto build) -> zc::Maybe<TypeId> {
    ZC_IF_SOME(type, materialize(child, bindings)) { return intern(TypeData(build(type))); }
    return zc::none;
  };

  if (p.is<PatternParameter>()) {
    const auto index = p.get<PatternParameter>().index;
    if (index < bindings.size() && bindings[index].isValid()) return bindings[index];
  } else if (p.is<PatternPrimitive>()) {
    return intern(TypeData(PrimitiveTypeData{p.get<PatternPrimitive>().kind}));
  } else if (p.is<PatternNominal>()) {
    const auto& value = p.get<PatternNominal>();
    ZC_IF_SOME(args, materializeAll(value.arguments.asPtr(), bindings)) {
      return intern(TypeData(NominalTypeData{value.definition, zc::mv(args)}));
    }
  } else if (p.is<PatternTuple>()) {
    ZC_IF_SOME(items, materializeAll(p.get<PatternTuple>().elements.asPtr(), bindings)) {
      return intern(TypeData(TupleTypeData{zc::mv(items)}));
    }
  } else if (p.is<PatternReference>()) {
    const auto& value = p.get<PatternReference>();
    return unary(value.referent,
                 [&](TypeId type) { return ReferenceTypeData{value.mutability, type}; });
  } else if (p.is<PatternRawPointer>()) {
    const auto& value = p.get<PatternRawPointer>();
    return unary(value.pointee,
                 [&](TypeId type) { return RawPointerTypeData{value.mutability, type}; });
  } else if (p.is<PatternDynamicArray>()) {
    return unary(p.get<PatternDynamicArray>().element,
                 [](TypeId type) { return DynamicArrayTypeData{type}; });
  } else if (p.is<PatternSlice>()) {
    return unary(p.get<PatternSlice>().element, [](TypeId type) { return SliceTypeData{type}; });
  } else if (p.is<PatternFixedArray>()) {
    const auto& value = p.get<PatternFixedArray>();
    return unary(value.element,
                 [&](TypeId type) { return FixedArrayTypeData{type, value.length}; });
  } else if (p.is<PatternObject>()) {
    const auto& object = p.get<PatternObject>();
    zc::Vector<ObjectFieldData> fields(object.fields.size());
    for (const auto& field : object.fields) {
      ZC_IF_SOME(type, materialize(field.type, bindings)) {
        fields.add(ObjectFieldData{field.name.clone(), type, field.mutability, field.presence});
      } else {
        return zc::none;
      }
    }
    return intern(TypeData(ObjectTypeData{zc::mv(fields)}));
  } else if (p.is<PatternFunction>()) {
    const auto& function = p.get<PatternFunction>().function;
    auto parameters = materializeAll(function.parameters.asPtr(), bindings);
    auto success = materialize(function.success, bindings);
    if (parameters == zc::none || success == zc::none) return zc::none;
    zc::Maybe<TypeId> raises;
    ZC_IF_SOME(written, function.raises) {
      raises = materialize(written, bindings);
      if (raises == zc::none) return zc::none;
    }
    return intern(TypeData(FunctionTypeData{zc::mv(ZC_ASSERT_NONNULL(parameters)),
                                            ZC_ASSERT_NONNULL(success), raises}));
  } else if (p.is<PatternExistential>()) {
    return materializeExistential(p.get<PatternExistential>().existential, bindings);
  } else if (p.is<PatternUnion>() || p.is<PatternIntersection>()) {
    const bool isUnion = p.is<PatternUnion>();
    const auto children = isUnion ? p.get<PatternUnion>().alternatives.asPtr()
                                  : p.get<PatternIntersection>().conjuncts.asPtr();
    ZC_IF_SOME(types, materializeAll(children, bindings)) {
      basic::stableSort(types.asPtr(), [&](TypeId left, TypeId right) {
        const auto a = builder.semanticTypes.get(left);
        const auto b = builder.semanticTypes.get(right);
        return lessBytes(a.get<type::SemanticTypeLookup>().key().bytes(),
                         b.get<type::SemanticTypeLookup>().key().bytes());
      });
      return isUnion ? intern(TypeData(UnionTypeData{zc::mv(types)}))
                     : intern(TypeData(IntersectionTypeData{zc::mv(types)}));
    }
  } else if (p.is<PatternInterfaceBound>()) {
    const auto& value = p.get<PatternInterfaceBound>().interface;
    ZC_IF_SOME(args, materializeAll(value.arguments.asPtr(), bindings)) {
      return intern(
          TypeData(InterfaceBoundTypeData{InterfaceInstantiation{value.interface, zc::mv(args)}}));
    }
  }
  return zc::none;
}

zc::Maybe<TypeId> ProjectionResolver::materializeExistential(const PatternExistentialType& pattern,
                                                             zc::ArrayPtr<const TypeId> bindings) {
  auto principal = materializeAll(pattern.principal.arguments.asPtr(), bindings);
  if (principal == zc::none) return zc::none;
  zc::Vector<ExistentialInterfaceData> additional(pattern.additionalInterfaces.size());
  for (const auto& interface : pattern.additionalInterfaces) {
    ZC_IF_SOME(args, materializeAll(interface.arguments.asPtr(), bindings)) {
      additional.add(ExistentialInterfaceData{interface.definition, zc::mv(args)});
    } else {
      return zc::none;
    }
  }
  zc::Vector<AssociatedTypeBindingData> associated(pattern.associatedBindings.size());
  for (const auto& binding : pattern.associatedBindings) {
    ZC_IF_SOME(type, materialize(binding.type, bindings)) {
      associated.add(AssociatedTypeBindingData{binding.associated, type});
    } else {
      return zc::none;
    }
  }
  zc::Vector<identity::DefId> markers(pattern.markers.size());
  markers.addAll(pattern.markers.asPtr());
  return intern(TypeData(ExistentialTypeData{
      ExistentialInterfaceData{pattern.principal.definition, zc::mv(ZC_ASSERT_NONNULL(principal))},
      zc::mv(additional), zc::mv(markers), zc::mv(associated)}));
}

bool ProjectionResolver::authorizedResult(const TypeKeyPattern& pattern) const {
  const auto available = [&](identity::DefId definition) {
    return builder.localDefinitionNode(definition) != zc::none ||
           builder.importedTypeSignature(definition) != zc::none;
  };
  const auto all = [&](zc::ArrayPtr<const TypeKeyPattern> patterns) {
    for (const auto& child : patterns) {
      if (!authorizedResult(child)) return false;
    }
    return true;
  };
  const auto& p = pattern.impl->value;
  if (p.is<PatternNominal>()) {
    const auto& value = p.get<PatternNominal>();
    return available(value.definition) && all(value.arguments.asPtr());
  }
  if (p.is<PatternInterfaceBound>()) {
    const auto& value = p.get<PatternInterfaceBound>().interface;
    return available(value.interface) && all(value.arguments.asPtr());
  }
  if (p.is<PatternExistential>()) {
    const auto& value = p.get<PatternExistential>().existential;
    if (!available(value.principal.definition) || !all(value.principal.arguments.asPtr())) {
      return false;
    }
    for (const auto& interface : value.additionalInterfaces) {
      if (!available(interface.definition) || !all(interface.arguments.asPtr())) return false;
    }
    for (const auto marker : value.markers) {
      if (!available(marker)) return false;
    }
    for (const auto& binding : value.associatedBindings) {
      if (!available(binding.associated) || !authorizedResult(binding.type)) return false;
    }
  }
  if (p.is<PatternObject>()) {
    for (const auto& field : p.get<PatternObject>().fields) {
      if (!authorizedResult(field.type)) return false;
    }
  }
  if (p.is<PatternFunction>()) {
    const auto& value = p.get<PatternFunction>().function;
    ZC_IF_SOME(raises, value.raises) {
      if (!authorizedResult(raises)) return false;
    }
    return all(value.parameters.asPtr()) && authorizedResult(value.success);
  }
  if (p.is<PatternTuple>()) return all(p.get<PatternTuple>().elements.asPtr());
  if (p.is<PatternUnion>()) return all(p.get<PatternUnion>().alternatives.asPtr());
  if (p.is<PatternIntersection>()) return all(p.get<PatternIntersection>().conjuncts.asPtr());
  if (p.is<PatternFixedArray>()) return authorizedResult(p.get<PatternFixedArray>().element);
  if (p.is<PatternDynamicArray>()) return authorizedResult(p.get<PatternDynamicArray>().element);
  if (p.is<PatternSlice>()) return authorizedResult(p.get<PatternSlice>().element);
  if (p.is<PatternReference>()) return authorizedResult(p.get<PatternReference>().referent);
  if (p.is<PatternRawPointer>()) return authorizedResult(p.get<PatternRawPointer>().pointee);
  return true;
}

zc::Maybe<identity::DefId> ProjectionResolver::directMember(identity::DefId interface) {
  ZC_IF_SOME(node, builder.localDefinitionNode(interface)) {
    ZC_IF_SOME(associated, builder.directAssociatedDefinitions(node)) {
      return builder.findDynAssociatedType(associated.asPtr(), name.text());
    }
  } else ZC_IF_SOME(signature, builder.importedInterface(interface)) {
    return builder.findDynAssociatedType(signature.associatedTypes.asPtr(), name.text());
  }
  return zc::none;
}

zc::Maybe<identity::DefId> ProjectionResolver::interfaceNamedBy(
    const SemanticSignature& signature) const {
  const auto& payload = signature.payload.variant();
  if (payload.is<InterfaceSignature>()) return signature.definition;
  if (payload.is<TypeAliasSignature>()) {
    ZC_IF_SOME(interface, builder.interfaceOf(payload.get<TypeAliasSignature>().target)) {
      return interface.interface;
    }
  }
  return zc::none;
}

bool ProjectionResolver::visibleInterface(identity::DefId interface) const {
  if (builder.localDefinitionNode(interface) != zc::none) return true;
  if (builder.importedSignatures == nullptr) return false;
  if (builder.importedSignatures->lookupDefinition(interface) != zc::none) return true;
  // A selected interface alias authorizes its target. Other support-only
  // interfaces (for instance an exported interface's parent) stay out of
  // unqualified lookup.
  for (const auto& module : builder.importedSignatures->modules()) {
    for (const auto& signature : module.lookupDefinitions()) {
      ZC_IF_SOME(target, interfaceNamedBy(signature)) {
        if (target == interface) return true;
      }
    }
  }
  return false;
}

void ProjectionResolver::reportCycle() {
  builder.recordSourceFailure(SignatureSourceDiagnostic::RecursiveTypeAliasCycle, site, {});
}

bool ProjectionResolver::isGeneric(identity::DefId associated) {
  ZC_IF_SOME(node, builder.localDefinitionNode(associated)) {
    const auto& tree = builder.boundModule.tree();
    return tree.contains(
        ast::NodeId(tree.node(node).payload.words[ast::kAssociatedTypeDeclTypeParamsIdWord]));
  }
  ZC_IF_SOME(signature, builder.importedTypeSignature(associated)) {
    const auto& payload = signature.payload.variant();
    if (payload.is<AssociatedTypeSignature>()) {
      return !payload.get<AssociatedTypeSignature>().genericParameters.empty();
    }
  }
  return true;
}

zc::Maybe<TypeId> ProjectionResolver::substitute(
    TypeId type, zc::ArrayPtr<const TypeSubstitution> substitutions,
    zc::Maybe<InterfaceSelfSubstitution> interfaceSelf) {
  auto result = substituteType(builder.semanticTypes, type, substitutions, interfaceSelf);
  if (result.is<TypeId>()) return result.get<TypeId>();
  return zc::none;
}

zc::Maybe<zc::Vector<TypeSubstitution>> ProjectionResolver::interfaceSubstitutions(
    const InterfaceInstantiation& interface) {
  zc::Vector<TypeSubstitution> result(interface.arguments.size());
  ZC_IF_SOME(nodes, builder.localInterfaceParameters(interface.interface)) {
    const auto ids = parameterIds(builder.boundModule, nodes);
    if (ids.size() != interface.arguments.size()) return zc::none;
    for (size_t i = 0; i < ids.size(); ++i) {
      ZC_IF_SOME(parameter, builder.identities.genericParameter(ids[i])) {
        result.add(TypeSubstitution{parameter.key().clone(), interface.arguments[i]});
      } else {
        return zc::none;
      }
    }
  } else ZC_IF_SOME(signature, builder.importedInterface(interface.interface)) {
    if (signature.genericParameters.size() != interface.arguments.size()) return zc::none;
    for (size_t i = 0; i < signature.genericParameters.size(); ++i) {
      result.add(TypeSubstitution{signature.genericParameters[i].parameter.clone(),
                                  interface.arguments[i]});
    }
  } else {
    return zc::none;
  }
  return result;
}

zc::Maybe<InterfaceInstantiation> ProjectionResolver::substituteInterface(
    const InterfaceInstantiation& interface, zc::ArrayPtr<const TypeSubstitution> substitutions) {
  auto result = copyInterface(interface);
  for (auto& argument : result.arguments) {
    ZC_IF_SOME(value, substitute(argument, substitutions)) {
      argument = value;
    } else {
      return zc::none;
    }
  }
  return result;
}

zc::Maybe<zc::Vector<InterfaceInstantiation>> ProjectionResolver::parents(
    const InterfaceInstantiation& interface) {
  zc::Vector<InterfaceInstantiation> result;
  auto substitutions = interfaceSubstitutions(interface);
  if (substitutions == zc::none) return zc::none;
  const auto mapping = ZC_ASSERT_NONNULL(substitutions).asPtr();
  ZC_IF_SOME(node, builder.localDefinitionNode(interface.interface)) {
    const auto& tree = builder.boundModule.tree();
    const ast::NodeId listNode(tree.node(node).payload.words[ast::kInterfaceDeclIfacesIdWord]);
    if (!tree.contains(listNode)) return result;
    const auto& list = tree.node(listNode);
    const ast::NodeList entries{list.payload.words[ast::kImplIfaceListIfacesFirstWord],
                                list.payload.words[ast::kImplIfaceListIfacesSizeWord]};
    const auto parameters =
        parameterIds(builder.boundModule,
                     ZC_ASSERT_NONNULL(builder.localInterfaceParameters(interface.interface)));
    SourceTypeBuilder parentBuilder(builder.boundModule, builder.identities, builder.semanticTypes,
                                    parameters.asPtr(), builder.sink, interface.interface, zc::none,
                                    builder.importedSignatures, false, builder.markerShapes,
                                    builder.localSignatures, builder.visitingAliases,
                                    builder.visitingProjections);
    for (const auto parent : tree.list(entries)) {
      auto value = parentBuilder.buildInterface(parent);
      if (value == zc::none) return zc::none;
      ZC_IF_SOME(built, substituteInterface(ZC_ASSERT_NONNULL(value), mapping)) {
        result.add(zc::mv(built));
      } else {
        return zc::none;
      }
    }
  } else ZC_IF_SOME(signature, builder.importedInterface(interface.interface)) {
    for (const auto& parent : signature.parents) {
      ZC_IF_SOME(built, substituteInterface(parent, mapping)) {
        result.add(zc::mv(built));
      } else {
        return zc::none;
      }
    }
  }
  return result;
}

zc::Vector<ProjectionMember> ProjectionResolver::members(
    const InterfaceInstantiation& qualification) {
  zc::Vector<ProjectionMember> result;
  struct Visit final {
    InterfaceInstantiation interface;
    size_t parentIndex;
  };
  zc::Vector<Visit> pending;
  pending.add(Visit{copyInterface(qualification), 0});
  for (size_t index = 0; index < pending.size(); ++index) {
    const auto& interface = pending[index].interface;
    ZC_IF_SOME(associated, directMember(interface.interface)) {
      result.add(ProjectionMember{associated, copyInterface(interface)});
      continue;
    }
    const size_t failureCount = builder.sink.size();
    auto inherited = parents(interface);
    if (inherited == zc::none) {
      if (builder.sink.size() == failureCount) unsupported();
      return {};
    }
    for (auto& parent : ZC_ASSERT_NONNULL(inherited)) {
      // Check the path before deduplicating diamond inheritance. Looking at
      // instantiations alone cannot detect a cycle that grows type arguments.
      for (size_t ancestor = index;; ancestor = pending[ancestor].parentIndex) {
        if (parent.interface == pending[ancestor].interface.interface) {
          unsupported();
          return {};
        }
        if (ancestor == 0) break;
      }
      bool seen = false;
      for (const auto& previous : pending) {
        if (sameInterface(parent, previous.interface)) {
          seen = true;
          break;
        }
      }
      if (!seen) pending.add(Visit{zc::mv(parent), index});
    }
  }
  return result;
}

void ProjectionResolver::matchCandidate(
    const ImplPattern& pattern, zc::ArrayPtr<const identity::GenericParameterKey> parameters,
    zc::Maybe<const InterfaceInstantiation&> qualification, bool selectMember, bool hasPredicates,
    ast::NodeId localImpl, zc::Maybe<const ImplHead&> importedImpl,
    zc::Vector<ProjectionCandidate>& result) {
  const auto interface = pattern.interface.interface;
  ZC_IF_SOME(requested, qualification) {
    if (requested.interface != interface) return;
  } else if (!visibleInterface(interface)) {
    return;
  }
  const auto associated = selectMember ? directMember(interface) : zc::Maybe<identity::DefId>();
  if (selectMember && associated == zc::none) return;
  zc::Vector<TypeId> bindings(parameters.size());
  bindings.resize(parameters.size());
  if (!match(pattern.self, subject, bindings.asPtr())) return;
  zc::Vector<TypeId> interfaceArgs;
  ZC_IF_SOME(requested, qualification) {
    if (!matchAll(pattern.interface.arguments.asPtr(), requested.arguments.asPtr(),
                  bindings.asPtr())) {
      return;
    }
    interfaceArgs.addAll(requested.arguments.asPtr());
  } else ZC_IF_SOME(args, materializeAll(pattern.interface.arguments.asPtr(), bindings.asPtr())) {
    interfaceArgs = zc::mv(args);
  } else {
    hasPredicates = true;
  }
  zc::Vector<TypeSubstitution> substitutions(parameters.size());
  for (size_t i = 0; i < parameters.size(); ++i) {
    if (bindings[i].isValid()) {
      substitutions.add(TypeSubstitution{parameters[i].clone(), bindings[i]});
    } else {
      hasPredicates = true;
    }
  }
  ProjectionCandidate candidate{{},
                                InterfaceInstantiation{interface, zc::mv(interfaceArgs)},
                                hasPredicates,
                                {},
                                zc::none,
                                zc::mv(substitutions)};
  ZC_IF_SOME(definition, associated) {
    candidate.associated = definition;
    ZC_IF_SOME(verified, importedImpl) {
      for (const auto& binding : verified.associatedBindings) {
        if (binding.associated == definition) candidate.importedBinding = binding.type;
      }
    } else {
      const auto& tree = builder.boundModule.tree();
      const auto& syntax = tree.node(localImpl);
      const ast::NodeId list(syntax.payload.words[ast::kStandaloneImplDeclMembersIdWord]);
      for (const auto member : tree.list(memberList(tree, list))) {
        const auto& entry = tree.node(member);
        if (entry.kind != ast::SyntaxKind::AssociatedTypeDecl) continue;
        const ast::IdentId written(entry.payload.words[ast::kAssociatedTypeDeclNameWord]);
        const auto bindingName = identity::SemanticIdentifier::fromSource(tree.ident(written));
        if (bindingName == zc::none || ZC_ASSERT_NONNULL(bindingName) != name) continue;
        if (candidate.localBinding ||
            tree.contains(
                ast::NodeId(entry.payload.words[ast::kAssociatedTypeDeclTypeParamsIdWord]))) {
          candidate.unsupported = true;
        }
        candidate.localBinding = member;
      }
    }
  }
  result.add(zc::mv(candidate));
}

zc::Vector<ProjectionCandidate> ProjectionResolver::candidates(
    zc::Maybe<const InterfaceInstantiation&> qualification, bool selectMember) {
  zc::Vector<ProjectionCandidate> result;
  cyclicHead = false;
  const auto& tree = builder.boundModule.tree();
  for (const auto& occurrence : builder.boundModule.definitions().impls()) {
    const auto& syntax = tree.node(occurrence.node);
    if (syntax.kind != ast::SyntaxKind::StandaloneImplDecl) continue;
    const ast::NodeId ifaceNode(syntax.payload.words[ast::kStandaloneImplDeclInterfaceWord]);
    const ast::NodeId selfNode(syntax.payload.words[ast::kStandaloneImplDeclForTyWord]);
    const auto params = genericList(
        tree, ast::NodeId(syntax.payload.words[ast::kStandaloneImplDeclTypeParamsIdWord]));
    const auto ids = parameterIds(builder.boundModule, params);
    zc::Vector<SignatureSourceFailureRef> headFailures;
    SourceTypeBuilder headBuilder(
        builder.boundModule, builder.identities, builder.semanticTypes, ids.asPtr(), headFailures,
        zc::none, zc::none, builder.importedSignatures, false, builder.markerShapes,
        builder.localSignatures, builder.visitingAliases, builder.visitingProjections);
    auto interface = headBuilder.buildPatternInterface(ifaceNode);
    if (interface == zc::none) continue;
    const auto interfaceDef = ZC_ASSERT_NONNULL(interface).interface;
    ZC_IF_SOME(requested, qualification) {
      if (requested.interface != interfaceDef) continue;
    } else if (!visibleInterface(interfaceDef)) {
      continue;
    }
    if (selectMember && directMember(interfaceDef) == zc::none) continue;
    auto self = headBuilder.build(selfNode);
    if (self == zc::none) {
      for (const auto& failure : headFailures) {
        if (failure.diagnostic == SignatureSourceDiagnostic::RecursiveTypeAliasCycle) {
          cyclicHead = true;
          break;
        }
      }
      continue;
    }
    zc::Vector<identity::GenericParameterKey> keys(ids.size());
    for (const auto id : ids) {
      ZC_IF_SOME(entry, builder.identities.genericParameter(id)) { keys.add(entry.key().clone()); }
    }
    ImplPattern pattern{zc::mv(ZC_ASSERT_NONNULL(interface)),
                        zc::mv(ZC_ASSERT_NONNULL(self).pattern)};
    matchCandidate(pattern, keys.asPtr(), qualification, selectMember,
                   hasImplPredicates(tree, syntax), occurrence.node, zc::none, result);
  }
  if (builder.importedSignatures == nullptr) return result;
  for (const auto& module : builder.importedSignatures->modules()) {
    for (const auto& head : module.projectionImplHeads()) {
      bool constrained = !head.whereConstraints.empty() || head.safety != ImplSafety::Safe;
      // Inline bounds are source constraints as well. Inspect them only on a
      // head already projected by the exact authorized source interface.
      ZC_IF_SOME(source, builder.identities.boundModule(module.sourceModule())) {
        for (const auto& occurrence : source.definitions().impls()) {
          if (occurrence.authority != head.impl) continue;
          constrained |= hasImplPredicates(source.tree(), source.tree().node(occurrence.node));
        }
      }
      matchCandidate(*head.pattern.decoded, head.genericParameters.asPtr(), qualification,
                     selectMember, constrained, {}, head, result);
    }
  }
  return result;
}

zc::Maybe<TypeId> ProjectionResolver::target(const ProjectionCandidate& candidate) {
  const auto mapping = candidate.substitutions.asPtr();
  ZC_IF_SOME(type, candidate.importedBinding) { return substitute(type, mapping); }
  const auto& tree = builder.boundModule.tree();
  if (!candidate.localBinding) return defaultType(candidate);
  const ast::NodeId rhs(
      tree.node(candidate.localBinding).payload.words[ast::kAssociatedTypeDeclDefaultTyWord]);
  SourceTypeBuilder bindingBuilder(builder.boundModule, builder.identities, builder.semanticTypes,
                                   {}, builder.sink, zc::none, zc::none, builder.importedSignatures,
                                   true, builder.markerShapes, builder.localSignatures,
                                   builder.visitingAliases, builder.visitingProjections);
  ZC_IF_SOME(built, bindingBuilder.buildAssociatedBinding(rhs, subject)) {
    return substitute(built.type, mapping);
  }
  return zc::none;
}

zc::Maybe<TypeId> ProjectionResolver::defaultType(const ProjectionCandidate& candidate) {
  const InterfaceSelfSubstitution self{candidate.interface.interface, subject};
  ZC_IF_SOME(node, builder.localDefinitionNode(candidate.associated)) {
    const auto& tree = builder.boundModule.tree();
    const ast::NodeId rhs(tree.node(node).payload.words[ast::kAssociatedTypeDeclDefaultTyWord]);
    if (!tree.contains(rhs)) return zc::none;
    auto mapping = interfaceSubstitutions(candidate.interface);
    if (mapping == zc::none) return zc::none;
    const auto ids = parameterIds(
        builder.boundModule,
        ZC_ASSERT_NONNULL(builder.localInterfaceParameters(candidate.interface.interface)));
    SourceTypeBuilder defaultBuilder(builder.boundModule, builder.identities, builder.semanticTypes,
                                     ids.asPtr(), builder.sink, candidate.interface.interface,
                                     zc::none, builder.importedSignatures, false,
                                     builder.markerShapes, builder.localSignatures,
                                     builder.visitingAliases, builder.visitingProjections);
    ZC_IF_SOME(built, defaultBuilder.build(rhs)) {
      return substitute(built.type, ZC_ASSERT_NONNULL(mapping).asPtr(), self);
    }
  } else ZC_IF_SOME(signature, builder.importedTypeSignature(candidate.associated)) {
    if (!signature.payload.variant().is<AssociatedTypeSignature>()) return zc::none;
    const auto& associated = signature.payload.variant().get<AssociatedTypeSignature>();
    ZC_IF_SOME(type, associated.defaultType) {
      ZC_IF_SOME(mapping, interfaceSubstitutions(candidate.interface)) {
        return substitute(type, mapping.asPtr(), self);
      }
    }
  }
  return zc::none;
}

zc::Maybe<identity::DefId> ProjectionResolver::uniqueVisibleDeclaration() {
  zc::Maybe<identity::DefId> result;
  const auto consider = [&](identity::DefId definition) {
    ZC_IF_SOME(member, directMember(definition)) {
      if (result != zc::none && ZC_ASSERT_NONNULL(result) != member) return false;
      result = member;
    }
    return true;
  };
  for (const auto& definition : builder.boundModule.bindings().definitions()) {
    if (definition.kind == identity::DefinitionKind::Interface && !consider(definition.identity)) {
      return zc::none;
    }
  }
  if (builder.importedSignatures == nullptr) return result;
  for (const auto& module : builder.importedSignatures->modules()) {
    for (const auto& signature : module.lookupDefinitions()) {
      ZC_IF_SOME(interface, interfaceNamedBy(signature)) {
        if (!consider(interface)) return zc::none;
      }
    }
  }
  return result;
}

void ProjectionResolver::missing(identity::DefId associated) {
  zc::Vector<SignatureSourceArgument> arguments;
  arguments.add(SourceTypeBuilder::definitionArg(associated));
  arguments.add(SourceTypeBuilder::typeArg(subject));
  builder.recordSourceFailure(SignatureSourceDiagnostic::NoAssociatedTypeProjection, site,
                              zc::mv(arguments));
}

void ProjectionResolver::ambiguous(zc::ArrayPtr<const identity::DefId> associated) {
  ZC_IF_SOME(failure,
             signatureSourceFailure(SignatureSourceDiagnostic::AmbiguousAssociatedTypeProjection,
                                    builder.boundModule, site, site)) {
    failure.arguments.add(SourceTypeBuilder::identifierArg(name.clone()));
    failure.arguments.add(SourceTypeBuilder::typeArg(subject));
    for (const auto definition : associated) {
      bool duplicate = false;
      for (const auto previous : failure.associatedTypeCandidates) {
        if (previous == definition) duplicate = true;
      }
      if (!duplicate) failure.associatedTypeCandidates.add(definition);
    }
    builder.sink.add(zc::mv(failure));
  }
}

void ProjectionResolver::unknown() {
  zc::Vector<SignatureSourceArgument> arguments;
  arguments.add(SourceTypeBuilder::identifierArg(name.clone()));
  arguments.add(SourceTypeBuilder::typeArg(subject));
  builder.recordSourceFailure(SignatureSourceDiagnostic::MemberNotFound, site, zc::mv(arguments));
}

void ProjectionResolver::unsupported() {
  builder.recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, site,
                              {});
}

zc::Maybe<BuiltSourceType> ProjectionResolver::resolve(
    zc::Maybe<InterfaceInstantiation> qualification) {
  if (containsOpenType(builder.semanticTypes, subject)) {
    unsupported();
    return zc::none;
  }
  zc::Maybe<ProjectionMember> member;
  ZC_IF_SOME(interface, qualification) {
    for (const auto argument : interface.arguments) {
      if (containsOpenType(builder.semanticTypes, argument)) {
        unsupported();
        return zc::none;
      }
    }
    const size_t failureCount = builder.sink.size();
    auto declared = members(interface);
    if (builder.sink.size() != failureCount) return zc::none;
    if (declared.empty()) {
      unknown();
      return zc::none;
    }
    if (declared.size() > 1) {
      zc::Vector<identity::DefId> definitions(declared.size());
      for (const auto& value : declared) { definitions.add(value.definition); }
      ambiguous(definitions.asPtr());
      return zc::none;
    }
    member = zc::mv(declared.front());
    const auto& selected = ZC_ASSERT_NONNULL(member);
    if (isGeneric(selected.definition)) {
      unsupported();
      return zc::none;
    }
    if (!sameInterface(selected.interface, interface)) {
      const auto explicitImpls = candidates(interface, false);
      if (explicitImpls.empty()) {
        if (cyclicHead) {
          reportCycle();
        } else {
          missing(selected.definition);
        }
        return zc::none;
      }
      if (explicitImpls.size() != 1 || explicitImpls.front().unsupported) {
        unsupported();
        return zc::none;
      }
    }
  }

  zc::Maybe<const InterfaceInstantiation&> requested;
  ZC_IF_SOME(selected, member) { requested = selected.interface; }
  auto found = candidates(requested, true);
  if (found.empty()) {
    if (cyclicHead) {
      reportCycle();
      return zc::none;
    }
    const auto definition = member == zc::none
                                ? uniqueVisibleDeclaration()
                                : zc::Maybe<identity::DefId>(ZC_ASSERT_NONNULL(member).definition);
    ZC_IF_SOME(associated, definition) {
      missing(associated);
    } else {
      unknown();
    }
    return zc::none;
  }
  for (const auto& candidate : found) {
    if (candidate.unsupported || isGeneric(candidate.associated)) {
      unsupported();
      return zc::none;
    }
  }
  if (found.size() > 1) {
    zc::Vector<identity::DefId> definitions(found.size());
    for (const auto& candidate : found) { definitions.add(candidate.associated); }
    ambiguous(definitions.asPtr());
    return zc::none;
  }
  const auto& candidate = found.front();
  const size_t failureCount = builder.sink.size();
  ZC_IF_SOME(type, target(candidate)) {
    if (!containsOpenType(builder.semanticTypes, type)) {
      ZC_IF_SOME(pattern, builder.patternForSemanticType(type)) {
        if (authorizedResult(pattern)) return BuiltSourceType{type, zc::mv(pattern)};
      }
    }
    unsupported();
  } else if (builder.sink.size() == failureCount) {
    missing(candidate.associated);
  }
  return zc::none;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildAssociatedBinding(
    ast::NodeId node, identity::SemanticTypeId subject) {
  const auto previous = associatedSelf;
  associatedSelf = subject;
  ZC_DEFER(associatedSelf = previous);
  return build(node);
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildAssociatedSelf() const {
  ZC_IF_SOME(subject, associatedSelf) {
    ZC_IF_SOME(pattern, patternForSemanticType(subject)) {
      return BuiltSourceType{subject, zc::mv(pattern)};
    }
  }
  return zc::none;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildProjectionSelf(ast::NodeId node) {
  if (associatedSelf != zc::none) return buildAssociatedSelf();
  const auto& tree = boundModule.tree();
  const auto buildNominal = [&](identity::DefId definition) -> zc::Maybe<BuiltSourceType> {
    ZC_IF_SOME(owner, materializedDefinition(boundModule.definitions(), definition)) {
      for (const auto& parameter : boundModule.definitions().genericParameters()) {
        auto parameterOwner = parameter.record.owner().definitionKey();
        if (parameterOwner != zc::none && ZC_ASSERT_NONNULL(parameterOwner) == owner.key) {
          recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, node,
                              {});
          return zc::none;
        }
      }
    }
    return buildNamedDefinition(definition, {}, node);
  };
  const auto buildImpl = [&](ast::NodeId declaration) -> zc::Maybe<BuiltSourceType> {
    const auto& syntax = tree.node(declaration);
    const ast::NodeId self(syntax.payload.words[ast::kStandaloneImplDeclForTyWord]);
    const auto parameters = genericList(
        tree, ast::NodeId(syntax.payload.words[ast::kStandaloneImplDeclTypeParamsIdWord]));
    const auto ids = parameterIds(boundModule, parameters);
    SourceTypeBuilder headBuilder(boundModule, identities, semanticTypes, ids.asPtr(), sink,
                                  zc::none, zc::none, importedSignatures, false, markerShapes,
                                  localSignatures, visitingAliases, visitingProjections);
    return headBuilder.build(self);
  };
  for (const auto& self : boundModule.bindings().selfTypes()) {
    if (self.syntax != node) continue;
    if (self.owner.is<binder::NominalSelfOwner>()) {
      return buildNominal(self.owner.get<binder::NominalSelfOwner>().definition);
    }
    if (self.owner.is<binder::ImplSelfOwner>()) {
      for (const auto& occurrence : boundModule.definitions().impls()) {
        if (occurrence.occurrence == self.owner.get<binder::ImplSelfOwner>().occurrence &&
            tree.node(occurrence.node).kind == ast::SyntaxKind::StandaloneImplDecl) {
          return buildImpl(occurrence.node);
        }
      }
    }
    recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, node, {});
    return zc::none;
  }

  // A plain Self::Item is retained as a path. Select the nearest type body
  // from its bound declaration inventory, excluding each owner's header.
  const auto use = tree.node(node).range;
  unsigned width = 0;
  zc::Maybe<identity::DefId> nominal;
  ast::NodeId implementation;
  const auto nearerBody = [&](uint32_t memberWord) {
    const ast::NodeId members(memberWord);
    if (!tree.contains(members)) return false;
    const auto body = tree.node(members).range;
    if (!body.contains(use.getStart()) || !body.contains(use.getEnd()) ||
        (width != 0 && body.getLength() >= width)) {
      return false;
    }
    width = body.getLength();
    return true;
  };
  for (const auto& entry : boundModule.definitions().definitions()) {
    if (!tree.contains(entry.node)) continue;
    const auto& declaration = tree.node(entry.node);
    switch (declaration.kind) {
      case ast::SyntaxKind::ClassDecl:
        if (!nearerBody(declaration.payload.words[ast::kClassDeclMembersIdWord])) continue;
        break;
      case ast::SyntaxKind::StructDecl:
        if (!nearerBody(declaration.payload.words[ast::kStructDeclMembersIdWord])) continue;
        break;
      case ast::SyntaxKind::ErrorDecl:
        if (!nearerBody(declaration.payload.words[ast::kErrorDeclMembersIdWord])) continue;
        break;
      case ast::SyntaxKind::EnumDeclaration:
        if (!nearerBody(declaration.payload.words[ast::kEnumDeclarationVariantsIdWord])) continue;
        break;
      case ast::SyntaxKind::InterfaceDecl:
        if (nearerBody(declaration.payload.words[ast::kInterfaceDeclMembersIdWord]))
          nominal = zc::none;
        continue;
      default:
        continue;
    }
    nominal = entry.definition;
  }
  for (const auto& entry : boundModule.definitions().impls()) {
    const auto& declaration = tree.node(entry.node);
    if (declaration.kind == ast::SyntaxKind::StandaloneImplDecl &&
        nearerBody(declaration.payload.words[ast::kStandaloneImplDeclMembersIdWord])) {
      implementation = entry.node;
    }
  }
  if (implementation) return buildImpl(implementation);
  ZC_IF_SOME(definition, nominal) { return buildNominal(definition); }
  recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, node, {});
  return zc::none;
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildProjection(ast::NodeId node) {
  for (const auto active : visitingProjections) {
    if (active != node) continue;
    recordSourceFailure(SignatureSourceDiagnostic::RecursiveTypeAliasCycle, node, {});
    return zc::none;
  }
  visitingProjections.add(node);
  ZC_DEFER(visitingProjections.removeLast());

  const auto& tree = boundModule.tree();
  const auto& syntax = tree.node(node);
  const ast::NodeId base(syntax.payload.words[ast::kAssociatedTypeProjectionExprBaseTyWord]);
  const ast::NodeId iface(syntax.payload.words[ast::kAssociatedTypeProjectionExprIfaceTyWord]);
  const ast::IdentId written(syntax.payload.words[ast::kAssociatedTypeProjectionExprNameWord]);
  const auto name = identity::SemanticIdentifier::fromSource(tree.ident(written));
  if (name == zc::none) return zc::none;
  auto subject = isBareSelfTypeExpr(tree, base) ? buildProjectionSelf(base) : build(base);
  if (subject == zc::none) return zc::none;
  if (containsOpenType(semanticTypes, ZC_ASSERT_NONNULL(subject).type)) {
    recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, node, {});
    return zc::none;
  }
  zc::Maybe<InterfaceInstantiation> qualification;
  if (iface) {
    const size_t failureCount = sink.size();
    qualification = buildInterface(iface);
    if (qualification == zc::none) {
      if (sink.size() == failureCount) recordInvalidInterfaceBound(iface);
      return zc::none;
    }
  }
  return ProjectionResolver(*this, node, ZC_ASSERT_NONNULL(name), ZC_ASSERT_NONNULL(subject).type)
      .resolve(zc::mv(qualification));
}

zc::Maybe<BuiltSourceType> SourceTypeBuilder::buildNamedProjection(ast::NodeId node,
                                                                   ast::IdentList prefix,
                                                                   ast::IdentId written,
                                                                   bool rooted,
                                                                   const ast::NodeList& arguments) {
  const auto& tree = boundModule.tree();
  const auto name = identity::SemanticIdentifier::fromSource(tree.ident(written));
  if (name == zc::none) return zc::none;
  for (const auto active : visitingProjections) {
    if (active != node) continue;
    recordSourceFailure(SignatureSourceDiagnostic::RecursiveTypeAliasCycle, node, {});
    return zc::none;
  }
  visitingProjections.add(node);
  ZC_DEFER(visitingProjections.removeLast());

  zc::Maybe<BuiltSourceType> subject;
  if (!rooted && prefix.size == 1 && tree.ident(tree.identList(prefix)[0]) == "Self"_zc) {
    subject = buildProjectionSelf(node);
  } else if (!rooted && prefix.size == 1 &&
             currentGenericParameter(tree.ident(tree.identList(prefix)[0]),
                                     tree.node(node).range) != zc::none) {
    recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, node, {});
    return zc::none;
  } else ZC_IF_SOME(definition, resolveTypePath(prefix, rooted)) {
    ZC_IF_SOME(entry, identities.definition(definition)) {
      if (entry.record().kind() != identity::DefinitionKind::TypeAlias &&
          !checkNamedTypeArgumentCount(definition, 0, node)) {
        return zc::none;
      }
    }
    subject = buildNamedDefinition(definition, {}, node);
  } else {
    recordUnresolvedTypeName(node);
    return zc::none;
  }
  if (subject == zc::none) return zc::none;
  if (!arguments.empty()) {
    recordSourceFailure(SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable, node, {});
    return zc::none;
  }
  return ProjectionResolver(*this, node, ZC_ASSERT_NONNULL(name), ZC_ASSERT_NONNULL(subject).type)
      .resolve(zc::none);
}

}  // namespace zomlang::compiler::checker::signature::detail
