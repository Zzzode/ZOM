// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/facts/closed-interface-hierarchy.h"

#include "compiler/type/type-substitution.h"
#include "zc/core/map.h"

namespace zomlang::compiler::checker::signature {
namespace {

using identity::SemanticTypeId;
using type::semantic::TypeSubstitution;

struct InterfaceFrame final {
  size_t instanceIndex;
  const InterfaceSignature& signature;
  zc::Vector<TypeSubstitution> substitutions;
  size_t nextParent = 0;
};

zc::Maybe<zc::Vector<InterfaceInstantiation>> traverseHierarchy(
    const type::SemanticTypeStore& types, const type::semantic::ExistentialInterfaceData& principal,
    InterfaceSignatureLookup& lookup,
    zc::FunctionParam<zc::Maybe<SemanticTypeId>(SemanticTypeId,
                                                zc::ArrayPtr<const TypeSubstitution>)>
        substitute) {
  zc::Vector<InterfaceInstantiation> instances;
  zc::Vector<InterfaceFrame> stack;
  zc::HashSet<identity::DefId> active;
  zc::HashMap<identity::DefId, zc::Vector<size_t>> seen;
  const auto enter = [&](InterfaceInstantiation&& instance) {
    const auto id = instance.interface;
    if (active.contains(id)) return false;
    auto& prior = seen.findOrCreate(id, [&] { return decltype(seen)::Entry{id, {}}; });
    for (const auto index : prior) {
      if (instances[index].arguments.asPtr() == instance.arguments.asPtr()) return true;
    }
    auto signature = lookup(id);
    if (signature == zc::none) return false;
    const auto& parameters = ZC_ASSERT_NONNULL(signature).genericParameters;
    if (parameters.size() != instance.arguments.size()) return false;
    for (const auto argument : instance.arguments) {
      if (!types.get(argument).is<type::SemanticTypeLookup>() ||
          type::semantic::containsOpenType(types, argument)) {
        return false;
      }
    }
    zc::Vector<TypeSubstitution> substitutions(parameters.size());
    for (const auto& parameter : parameters) {
      if (parameter.index >= instance.arguments.size()) return false;
      substitutions.add(
          TypeSubstitution{parameter.parameter.clone(), instance.arguments[parameter.index]});
    }
    const auto index = instances.size();
    prior.add(index);
    active.insert(id);
    instances.add(zc::mv(instance));
    stack.add(InterfaceFrame{index, ZC_ASSERT_NONNULL(signature), zc::mv(substitutions)});
    return true;
  };

  zc::Vector<SemanticTypeId> arguments(principal.arguments.size());
  arguments.addAll(principal.arguments.asPtr());
  if (!enter(InterfaceInstantiation{principal.definition, zc::mv(arguments)})) return zc::none;
  while (!stack.empty()) {
    auto& frame = stack.back();
    if (frame.nextParent == frame.signature.parents.size()) {
      active.eraseMatch(instances[frame.instanceIndex].interface);
      stack.removeLast();
      continue;
    }
    // The signature orders parent edges by their canonical instantiation records.
    const auto& parent = frame.signature.parents[frame.nextParent++];
    zc::Vector<SemanticTypeId> parentArguments(parent.arguments.size());
    for (const auto argument : parent.arguments) {
      auto concrete = substitute(argument, frame.substitutions.asPtr());
      if (concrete == zc::none) return zc::none;
      parentArguments.add(ZC_ASSERT_NONNULL(concrete));
    }
    if (!enter(InterfaceInstantiation{parent.interface, zc::mv(parentArguments)})) return zc::none;
  }
  return zc::mv(instances);
}

}  // namespace

zc::Maybe<zc::Vector<InterfaceInstantiation>> closedInterfaceHierarchy(
    type::SemanticTypeStore& types, const type::semantic::ExistentialInterfaceData& principal,
    InterfaceSignatureLookup lookup) {
  auto substitute =
      [&](SemanticTypeId argument,
          zc::ArrayPtr<const TypeSubstitution> replacements) -> zc::Maybe<SemanticTypeId> {
    auto result = type::semantic::substituteType(types, argument, replacements);
    if (!result.is<SemanticTypeId>()) return zc::none;
    return result.get<SemanticTypeId>();
  };
  return traverseHierarchy(types, principal, lookup, substitute);
}

zc::Maybe<zc::Vector<InterfaceInstantiation>> closedInterfaceHierarchy(
    const type::SemanticTypeStore& types, const type::semantic::ExistentialInterfaceData& principal,
    InterfaceSignatureLookup lookup) {
  return traverseHierarchy(types, principal, lookup, [&](auto argument, auto substitutions) {
    return type::semantic::findSubstitutedType(types, argument, substitutions);
  });
}

zc::Maybe<identity::ImplId> findClosedImpl(const type::SemanticTypeStore& types,
                                           const CheckerIdentityAuthority& identities,
                                           zc::ArrayPtr<const ImplHead> heads,
                                           SemanticTypeId source,
                                           const InterfaceInstantiation& interface) {
  zc::Maybe<identity::ImplId> selected;
  for (const auto& head : heads) {
    using Codec = SignatureFactsCanonicalCodec;
    if (head.selfType != source || !head.genericParameters.empty() ||
        !head.whereConstraints.empty() ||
        Codec::implPatternInterface(head.pattern) != interface.interface ||
        !Codec::matchesClosedImplPattern(head.pattern, source, interface.interface,
                                         interface.arguments.asPtr(), types, identities)) {
      continue;
    }
    if (selected != zc::none) return zc::none;
    selected = head.impl;
  }
  return selected;
}

}  // namespace zomlang::compiler::checker::signature
