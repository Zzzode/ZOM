// Copyright (c) 2026 Zode.Z. All rights reserved.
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
// See the License for the specific language governing permissions and
// limitations under the License.

#include "compiler/type/type-substitution.h"

#include <algorithm>

#include "compiler/type/semantic-type-data.h"
#include "zc/core/debug.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::type::semantic {

/// \brief Applies one simultaneous substitution to a closed semantic type.
class SubstitutionWalker final {
public:
  SubstitutionWalker(const SemanticTypeStore& store,
                     zc::ArrayPtr<const TypeSubstitution> substitutions,
                     zc::Maybe<InterfaceSelfSubstitution> interfaceSelf,
                     zc::Maybe<SemanticTypeStore&> destination)
      : store(store),
        substitutions(substitutions),
        interfaceSelf(interfaceSelf),
        destination(destination) {}

  SubstituteTypeResult walk(identity::SemanticTypeId id) {
    auto lookup = store.get(id);
    if (lookup.is<identity::IdentityInvariant>()) {
      return zc::mv(lookup.get<identity::IdentityInvariant>());
    }
    const auto& data = lookup.get<SemanticTypeLookup>().data();
    switch (data.tag()) {
      case TypeDataTag::Primitive:
        return id;
      case TypeDataTag::InterfaceSelf:
        ZC_IF_SOME(mapping, interfaceSelf) {
          if (mapping.interface == data.get<InterfaceSelfTypeData>().interface) {
            return replacement(mapping.subject);
          }
        }
        return id;
      case TypeDataTag::TypeParameter: {
        const auto& parameter = data.get<TypeParameterTypeData>().parameter;
        for (const auto& candidate : substitutions) {
          if (candidate.parameter != parameter) continue;
          return replacement(candidate.argument);
        }
        return id;
      }
      case TypeDataTag::Tuple:
        return rewriteTypes(id, data.get<TupleTypeData>().elements.asPtr(),
                            [](auto&& elements) { return TupleTypeData{zc::mv(elements)}; });
      case TypeDataTag::Object: {
        zc::Vector<ObjectFieldData> fields;
        ZC_IF_SOME(failure, rewriteSequence(
                                data.get<ObjectTypeData>().fields.asPtr(), fields,
                                [](const auto& field) { return field.type; },
                                [](const auto& field, auto type) {
                                  return ObjectFieldData{field.name.clone(), type, field.mutability,
                                                         field.presence};
                                })) {
          return zc::mv(failure);
        }
        if (fields.empty()) return id;
        return rebuild(TypeData(ObjectTypeData{zc::mv(fields)}));
      }
      case TypeDataTag::DynamicArray:
        return rewriteType(id, data.get<DynamicArrayTypeData>().element,
                           [](auto element) { return DynamicArrayTypeData{element}; });
      case TypeDataTag::Slice:
        return rewriteType(id, data.get<SliceTypeData>().element,
                           [](auto element) { return SliceTypeData{element}; });
      case TypeDataTag::FixedArray: {
        const auto& fixed = data.get<FixedArrayTypeData>();
        return rewriteType(id, fixed.element,
                           [&](auto element) { return FixedArrayTypeData{element, fixed.length}; });
      }
      case TypeDataTag::Function:
        return rewriteFunction(id, data.get<FunctionTypeData>());
      case TypeDataTag::Nominal: {
        const auto& nominal = data.get<NominalTypeData>();
        return rewriteTypes(id, nominal.arguments.asPtr(), [&](auto&& arguments) {
          return NominalTypeData{nominal.definition, zc::mv(arguments)};
        });
      }
      case TypeDataTag::Union:
        return rewriteSet(id, data.get<UnionTypeData>().alternatives.asPtr(), true);
      case TypeDataTag::Intersection:
        return rewriteSet(id, data.get<IntersectionTypeData>().conjuncts.asPtr(), false);
      case TypeDataTag::Reference: {
        const auto& reference = data.get<ReferenceTypeData>();
        return rewriteType(id, reference.referent, [&](auto referent) {
          return ReferenceTypeData{reference.mutability, referent};
        });
      }
      case TypeDataTag::RawPointer: {
        const auto& pointer = data.get<RawPointerTypeData>();
        return rewriteType(id, pointer.pointee, [&](auto pointee) {
          return RawPointerTypeData{pointer.mutability, pointee};
        });
      }
      case TypeDataTag::Existential:
        return rewriteExistential(id, data.get<ExistentialTypeData>());
      case TypeDataTag::InterfaceBound: {
        const auto& bound = data.get<InterfaceBoundTypeData>().interface;
        return rewriteTypes(id, bound.arguments.asPtr(), [&](auto&& arguments) {
          return InterfaceBoundTypeData{InterfaceInstantiation{bound.interface, zc::mv(arguments)}};
        });
      }
    }
    ZC_UNREACHABLE
  }

private:
  using TypeId = identity::SemanticTypeId;
  using Failure = zc::Maybe<identity::IdentityInvariant>;

  template <typename Entry, typename ReadType, typename ReplaceType>
  Failure rewriteSequence(zc::ArrayPtr<const Entry> inputs, zc::Vector<Entry>& outputs,
                          ReadType readType, ReplaceType replaceType) {
    for (size_t index = 0; index < inputs.size(); ++index) {
      const auto& input = inputs[index];
      const auto original = readType(input);
      SubstituteTypeResult replacement = walk(original);
      if (replacement.is<identity::IdentityInvariant>()) {
        return zc::mv(replacement.get<identity::IdentityInvariant>());
      }
      const auto type = replacement.get<TypeId>();
      if (outputs.empty()) {
        if (type == original) continue;
        outputs.reserve(inputs.size());
        for (const auto& prefix : inputs.first(index)) {
          outputs.add(replaceType(prefix, readType(prefix)));
        }
      }
      outputs.add(replaceType(input, type));
    }
    return zc::none;
  }

  Failure walkAll(zc::ArrayPtr<const TypeId> inputs, zc::Vector<TypeId>& outputs) {
    return rewriteSequence(
        inputs, outputs, [](auto id) { return id; }, [](auto, auto type) { return type; });
  }

  template <typename Build>
  SubstituteTypeResult rewriteType(TypeId id, TypeId original, Build build) {
    auto replacement = walk(original);
    if (replacement.is<identity::IdentityInvariant>()) return replacement;
    const auto type = replacement.get<TypeId>();
    if (type == original) return id;
    return rebuild(TypeData(build(type)));
  }

  template <typename Build>
  SubstituteTypeResult rewriteTypes(TypeId id, zc::ArrayPtr<const TypeId> originals, Build build) {
    zc::Vector<TypeId> replacements;
    ZC_IF_SOME(failure, walkAll(originals, replacements)) { return zc::mv(failure); }
    if (replacements.empty()) return id;
    return rebuild(TypeData(build(zc::mv(replacements))));
  }

  SubstituteTypeResult rewriteFunction(TypeId id, const FunctionTypeData& function) {
    zc::Vector<TypeId> parameters;
    ZC_IF_SOME(failure, walkAll(function.parameters.asPtr(), parameters)) {
      return zc::mv(failure);
    }
    auto success = walk(function.success);
    if (success.is<identity::IdentityInvariant>()) return success;
    const auto result = success.get<TypeId>();
    bool changed = !parameters.empty() || result != function.success;

    auto raises = function.raises;
    ZC_IF_SOME(original, function.raises) {
      auto replacement = walk(original);
      if (replacement.is<identity::IdentityInvariant>()) return replacement;
      const auto type = replacement.get<TypeId>();
      changed |= type != original;
      raises = type;
    }
    if (!changed) return id;
    if (parameters.empty()) parameters.addAll(function.parameters.asPtr());
    return rebuild(TypeData(FunctionTypeData{zc::mv(parameters), result, zc::mv(raises)}));
  }

  SubstituteTypeResult rewriteSet(TypeId id, zc::ArrayPtr<const TypeId> originals, bool isUnion) {
    zc::Vector<TypeId> types;
    ZC_IF_SOME(failure, walkAll(originals, types)) { return zc::mv(failure); }
    if (types.empty()) return id;

    const auto identityKind = isUnion ? PrimitiveKind::Never : PrimitiveKind::Any;
    const auto absorbingKind = isUnion ? PrimitiveKind::Any : PrimitiveKind::Never;
    struct Member final {
      TypeId id;
      zc::ArrayPtr<const uint8_t> key;
    };
    zc::Vector<Member> members;
    const auto appendMember = [&](TypeId member, const SemanticTypeLookup& lookup) {
      members.add(Member{member, lookup.key().bytes()});
    };
    for (const auto type : types) {
      auto entry = store.get(type);
      if (entry.is<identity::IdentityInvariant>()) {
        return zc::mv(entry.get<identity::IdentityInvariant>());
      }
      const auto& lookup = entry.get<SemanticTypeLookup>();
      const auto& data = lookup.data();
      ZC_IF_SOME(kind, data.primitiveKind()) {
        if (kind == absorbingKind) return type;
        if (kind == identityKind) continue;
      }
      zc::ArrayPtr<const TypeId> nested;
      if (isUnion && data.is<UnionTypeData>()) {
        nested = data.get<UnionTypeData>().alternatives.asPtr();
      } else if (!isUnion && data.is<IntersectionTypeData>()) {
        nested = data.get<IntersectionTypeData>().conjuncts.asPtr();
      } else {
        appendMember(type, lookup);
        continue;
      }
      // Every admitted nested set is already flat and contains only proper members.
      for (const auto member : nested) {
        auto nestedEntry = store.get(member);
        if (nestedEntry.is<identity::IdentityInvariant>()) {
          return zc::mv(nestedEntry.get<identity::IdentityInvariant>());
        }
        appendMember(member, nestedEntry.get<SemanticTypeLookup>());
      }
    }
    if (members.empty()) return rebuild(TypeData(PrimitiveTypeData{identityKind}));
    // zc provides no comparison sort for a mutable array view.
    std::sort(members.begin(), members.end(), [](const auto& left, const auto& right) {
      return std::lexicographical_compare(left.key.begin(), left.key.end(), right.key.begin(),
                                          right.key.end());
    });
    types.clear();
    for (const auto& member : members) {
      if (types.empty() || types.back() != member.id) types.add(member.id);
    }
    if (types.size() == 1) return types[0];
    if (isUnion) return rebuild(TypeData(UnionTypeData{zc::mv(types)}));
    return rebuild(TypeData(IntersectionTypeData{zc::mv(types)}));
  }

  SubstituteTypeResult rewriteExistential(TypeId id, const ExistentialTypeData& existential) {
    zc::Vector<TypeId> principal;
    ZC_IF_SOME(failure, walkAll(existential.principal.arguments.asPtr(), principal)) {
      return zc::mv(failure);
    }
    const auto cloneInterface = [](const ExistentialInterfaceData& interface) {
      zc::Vector<TypeId> arguments;
      arguments.addAll(interface.arguments.asPtr());
      return ExistentialInterfaceData{interface.definition, zc::mv(arguments)};
    };
    const auto additional = existential.additionalInterfaces.asPtr();
    zc::Vector<ExistentialInterfaceData> interfaces;
    for (size_t index = 0; index < additional.size(); ++index) {
      const auto& interface = additional[index];
      zc::Vector<TypeId> arguments;
      ZC_IF_SOME(failure, walkAll(interface.arguments.asPtr(), arguments)) {
        return zc::mv(failure);
      }
      if (arguments.empty()) {
        if (!interfaces.empty()) interfaces.add(cloneInterface(interface));
        continue;
      }
      if (interfaces.empty()) {
        interfaces.reserve(additional.size());
        for (const auto& prefix : additional.first(index)) {
          interfaces.add(cloneInterface(prefix));
        }
      }
      interfaces.add(ExistentialInterfaceData{interface.definition, zc::mv(arguments)});
    }
    zc::Vector<AssociatedTypeBindingData> bindings;
    ZC_IF_SOME(failure, rewriteSequence(
                            existential.associatedBindings.asPtr(), bindings,
                            [](const auto& binding) { return binding.type; },
                            [](const auto& binding, auto type) {
                              return AssociatedTypeBindingData{binding.associated, type};
                            })) {
      return zc::mv(failure);
    }
    const bool changed = !principal.empty() || !interfaces.empty() || !bindings.empty();
    if (!changed) return id;
    if (principal.empty()) principal.addAll(existential.principal.arguments.asPtr());
    if (interfaces.empty()) {
      for (const auto& interface : additional) interfaces.add(cloneInterface(interface));
    }
    if (bindings.empty()) bindings.addAll(existential.associatedBindings.asPtr());
    zc::Vector<identity::DefId> markers;
    markers.addAll(existential.markers.asPtr());
    // Markers and associated binding names keep their already canonical order.
    return intern(store.canonicalizeSubstitutedExistential(ExistentialTypeData{
        ExistentialInterfaceData{existential.principal.definition, zc::mv(principal)},
        zc::mv(interfaces), zc::mv(markers), zc::mv(bindings)}));
  }

  SubstituteTypeResult rebuild(TypeData&& data) {
    return intern(store.canonicalizeClosed(zc::mv(data)));
  }

  SubstituteTypeResult intern(SemanticTypeAdmissionResult&& canonical) {
    if (canonical.is<identity::IdentityInvariant>()) {
      return zc::mv(canonical.get<identity::IdentityInvariant>());
    }
    auto& payload = canonical.get<CanonicalTypeData>();
    auto resolved = destination == zc::none
                        ? store.findInterned(payload)
                        : ZC_ASSERT_NONNULL(destination).intern(zc::mv(payload));
    if (resolved.is<identity::IdentityInvariant>()) {
      return zc::mv(resolved.get<identity::IdentityInvariant>());
    }
    return resolved.get<SemanticTypeInterned>().id;
  }

  SubstituteTypeResult replacement(identity::SemanticTypeId id) {
    // Validate the replacement handle without substituting within its contents.
    auto lookup = store.get(id);
    if (lookup.is<identity::IdentityInvariant>()) {
      return zc::mv(lookup.get<identity::IdentityInvariant>());
    }
    return id;
  }

  const SemanticTypeStore& store;
  zc::ArrayPtr<const TypeSubstitution> substitutions;
  zc::Maybe<InterfaceSelfSubstitution> interfaceSelf;
  zc::Maybe<SemanticTypeStore&> destination;
};

SubstituteTypeResult substituteType(SemanticTypeStore& store, identity::SemanticTypeId type,
                                    zc::ArrayPtr<const TypeSubstitution> substitutions,
                                    zc::Maybe<InterfaceSelfSubstitution> interfaceSelf) {
  if (substitutions.size() == 0 && interfaceSelf == zc::none) { return type; }
  SubstitutionWalker walker(store, substitutions, interfaceSelf, store);
  return walker.walk(type);
}

zc::Maybe<identity::SemanticTypeId> findSubstitutedType(
    const SemanticTypeStore& store, identity::SemanticTypeId type,
    zc::ArrayPtr<const TypeSubstitution> substitutions) {
  auto result = SubstitutionWalker(store, substitutions, zc::none, zc::none).walk(type);
  if (!result.is<identity::SemanticTypeId>()) return zc::none;
  return result.get<identity::SemanticTypeId>();
}

namespace {

/// \brief Stack-local recursive search for any TypeParameter leaf.
class TypeParameterSearch final {
public:
  TypeParameterSearch(const SemanticTypeStore& store, bool includeInterfaceSelf)
      : storeValue(store), includeInterfaceSelf(includeInterfaceSelf) {}

  bool walk(identity::SemanticTypeId id) {
    auto lookup = storeValue.get(id);
    if (!lookup.is<SemanticTypeLookup>()) { return false; }
    const auto& data = lookup.get<SemanticTypeLookup>().data();
    switch (data.tag()) {
      case TypeDataTag::Primitive:
        return false;
      case TypeDataTag::InterfaceSelf:
        return includeInterfaceSelf;
      case TypeDataTag::TypeParameter:
        return true;
      case TypeDataTag::Tuple:
        return walkAll(data.get<TupleTypeData>().elements);
      case TypeDataTag::Object:
        for (const auto& field : data.get<ObjectTypeData>().fields) {
          if (walk(field.type)) { return true; }
        }
        return false;
      case TypeDataTag::DynamicArray:
        return walk(data.get<DynamicArrayTypeData>().element);
      case TypeDataTag::Slice:
        return walk(data.get<SliceTypeData>().element);
      case TypeDataTag::FixedArray:
        return walk(data.get<FixedArrayTypeData>().element);
      case TypeDataTag::Function: {
        const auto& function = data.get<FunctionTypeData>();
        if (walkAll(function.parameters)) { return true; }
        if (walk(function.success)) { return true; }
        ZC_IF_SOME(raises, function.raises) {
          if (walk(raises)) { return true; }
        }
        return false;
      }
      case TypeDataTag::Nominal:
        return walkAll(data.get<NominalTypeData>().arguments);
      case TypeDataTag::Union:
        return walkAll(data.get<UnionTypeData>().alternatives);
      case TypeDataTag::Intersection:
        return walkAll(data.get<IntersectionTypeData>().conjuncts);
      case TypeDataTag::Reference:
        return walk(data.get<ReferenceTypeData>().referent);
      case TypeDataTag::RawPointer:
        return walk(data.get<RawPointerTypeData>().pointee);
      case TypeDataTag::Existential: {
        const auto& existential = data.get<ExistentialTypeData>();
        if (walkAll(existential.principal.arguments)) { return true; }
        for (const auto& interface : existential.additionalInterfaces) {
          if (walkAll(interface.arguments)) { return true; }
        }
        for (const auto& binding : existential.associatedBindings) {
          if (walk(binding.type)) { return true; }
        }
        return false;
      }
      case TypeDataTag::InterfaceBound:
        return walkAll(data.get<InterfaceBoundTypeData>().interface.arguments);
    }
    ZC_UNREACHABLE
  }

private:
  bool walkAll(zc::ArrayPtr<const identity::SemanticTypeId> ids) {
    for (const auto id : ids) {
      if (walk(id)) { return true; }
    }
    return false;
  }

  const SemanticTypeStore& storeValue;
  bool includeInterfaceSelf;
};

}  // namespace

bool containsTypeParameter(SemanticTypeStore& store, identity::SemanticTypeId type) {
  TypeParameterSearch search(store, false);
  return search.walk(type);
}

bool containsOpenType(const SemanticTypeStore& store, identity::SemanticTypeId type) {
  TypeParameterSearch search(store, true);
  return search.walk(type);
}

}  // namespace zomlang::compiler::type::semantic
