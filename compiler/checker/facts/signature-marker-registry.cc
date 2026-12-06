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
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/checker-bound-module-view.h"
#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts-build-internal.h"
#include "compiler/identity/canonical/canonical-encoder.h"

namespace zomlang::compiler::checker::signature {

using detail::bindingInventoryMatches;
using detail::buildReject;
using detail::checkerInvariant;
using detail::clonePlainVector;
using detail::encodePolicyConfigurationEntry;
using detail::invalidContextInvariant;
using detail::lessBytes;
using detail::sameBytes;

namespace {

using detail::authorityDefinitionId;
using detail::resolveHeritageParent;

struct DirectInterfaceShape final {
  identity::DefId interface;
  identity::ModuleId module;
  ast::NodeId declaration;
  bool hasGenerics;
  bool hasBehavior;
  zc::Vector<identity::DefId> parents;
};

zc::Maybe<DirectInterfaceShape> inspectDirectInterface(
    const ast::Tree& tree, const binder::ImmutableBindingMetadata& metadata,
    const binder::ImmutableDefinitionInventory& definitions,
    const CheckerIdentityAuthority& identities,
    const binder::MaterializedDefinitionInventoryEntry& definition, identity::ModuleId module) {
  if (!tree.contains(definition.node)) { return zc::none; }
  const auto& syntax = tree.node(definition.node);
  if (syntax.kind != ast::SyntaxKind::InterfaceDecl) { return zc::none; }

  bool hasGenerics = false;
  const ast::NodeId generics(syntax.payload.words[ast::kInterfaceDeclTypeParamsIdWord]);
  if (tree.contains(generics)) {
    const auto& genericSyntax = tree.node(generics);
    if (genericSyntax.kind != ast::SyntaxKind::GenericParams) { return zc::none; }
    const ast::NodeList parameters{genericSyntax.payload.words[ast::kGenericParamsParamsFirstWord],
                                   genericSyntax.payload.words[ast::kGenericParamsParamsSizeWord]};
    if (!tree.contains(parameters)) { return zc::none; }
    hasGenerics = !parameters.empty();
  }

  bool hasBehavior = false;
  const ast::NodeId members(syntax.payload.words[ast::kInterfaceDeclMembersIdWord]);
  if (tree.contains(members)) {
    const auto& memberSyntax = tree.node(members);
    if (memberSyntax.kind != ast::SyntaxKind::ClassMemberList) { return zc::none; }
    const ast::NodeList memberList{
        memberSyntax.payload.words[ast::kClassMemberListMembersFirstWord],
        memberSyntax.payload.words[ast::kClassMemberListMembersSizeWord]};
    if (!tree.contains(memberList)) { return zc::none; }
    hasBehavior = !memberList.empty();
  }

  zc::Vector<identity::DefId> parentDefinitions;
  const ast::NodeId parentNode(syntax.payload.words[ast::kInterfaceDeclIfacesIdWord]);
  if (tree.contains(parentNode)) {
    const auto& parentSyntax = tree.node(parentNode);
    if (parentSyntax.kind != ast::SyntaxKind::ImplIfaceList) { return zc::none; }
    const ast::NodeList parentList{parentSyntax.payload.words[ast::kImplIfaceListIfacesFirstWord],
                                   parentSyntax.payload.words[ast::kImplIfaceListIfacesSizeWord]};
    if (!tree.contains(parentList)) { return zc::none; }
    for (const auto parent : tree.list(parentList)) {
      if (!tree.contains(parent)) return zc::none;
      const auto& parentType = tree.node(parent);
      if (parentType.kind != ast::SyntaxKind::NamedTypeExpr) return zc::none;
      auto resolved = resolveHeritageParent(tree, metadata, parent);
      if (resolved == zc::none) return zc::none;
      ZC_IF_SOME(value, resolved) {
        auto canonical = authorityDefinitionId(definitions, identities, value);
        if (canonical == zc::none) return zc::none;
        auto entry = identities.definition(ZC_ASSERT_NONNULL(canonical));
        if (entry == zc::none) return zc::none;
        ZC_IF_SOME(definitionEntry, entry) {
          if (definitionEntry.record().kind() != identity::DefinitionKind::Interface) {
            return zc::none;
          }
        }
        for (const auto previous : parentDefinitions) {
          if (previous == ZC_ASSERT_NONNULL(canonical)) return zc::none;
        }
        parentDefinitions.add(ZC_ASSERT_NONNULL(canonical));
      }
    }
  }
  return DirectInterfaceShape{definition.definition, module,      definition.node,
                              hasGenerics,           hasBehavior, zc::mv(parentDefinitions)};
}

}  // namespace

struct VerifiedMarkerShapeInventory::Impl final {
  Impl(identity::SemanticContextBrand semanticContext,
       identity::ContextFingerprint&& contextFingerprint, MarkerShapeInventoryRevision&& revision,
       zc::Vector<InterfaceMarkerShapeFact>&& shapes)
      : semanticContext(semanticContext),
        contextFingerprint(zc::mv(contextFingerprint)),
        revision(zc::mv(revision)),
        shapes(zc::mv(shapes)) {}

  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  MarkerShapeInventoryRevision revision;
  zc::Vector<InterfaceMarkerShapeFact> shapes;
};

VerifiedMarkerShapeInventory::VerifiedMarkerShapeInventory(zc::Own<Impl>&& input) noexcept
    : impl(zc::mv(input)) {}
VerifiedMarkerShapeInventory::~VerifiedMarkerShapeInventory() noexcept(false) = default;
VerifiedMarkerShapeInventory::VerifiedMarkerShapeInventory(
    VerifiedMarkerShapeInventory&&) noexcept = default;
VerifiedMarkerShapeInventory& VerifiedMarkerShapeInventory::operator=(
    VerifiedMarkerShapeInventory&&) noexcept = default;

identity::SemanticContextBrand VerifiedMarkerShapeInventory::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedMarkerShapeInventory::contextFingerprint()
    const noexcept {
  return impl->contextFingerprint;
}
const MarkerShapeInventoryRevision& VerifiedMarkerShapeInventory::revision() const noexcept {
  return impl->revision;
}
zc::ArrayPtr<const InterfaceMarkerShapeFact> VerifiedMarkerShapeInventory::shapes() const noexcept {
  return impl->shapes.asPtr();
}
zc::Maybe<InterfaceMarkerShape> VerifiedMarkerShapeInventory::shape(
    identity::DefId interface) const noexcept {
  for (const auto& fact : impl->shapes) {
    if (fact.interface == interface) { return fact.shape; }
  }
  return zc::none;
}

struct VerifiedMarkerPolicyRegistry::Impl final {
  Impl(identity::SemanticContextBrand semanticContext,
       identity::ContextFingerprint&& contextFingerprint,
       const identity::Sha256Digest& configurationRevision,
       const MarkerShapeInventoryRevision& shapeInventoryRevision,
       MarkerPolicyRegistryRevision&& revision, zc::Vector<MarkerPolicyEntry>&& entries)
      : semanticContext(semanticContext),
        contextFingerprint(zc::mv(contextFingerprint)),
        configurationRevision(configurationRevision),
        shapeInventoryRevision(shapeInventoryRevision),
        revision(zc::mv(revision)),
        entries(zc::mv(entries)) {}

  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::Sha256Digest configurationRevision;
  MarkerShapeInventoryRevision shapeInventoryRevision;
  MarkerPolicyRegistryRevision revision;
  zc::Vector<MarkerPolicyEntry> entries;
};

VerifiedMarkerPolicyRegistry::VerifiedMarkerPolicyRegistry(zc::Own<Impl>&& input) noexcept
    : impl(zc::mv(input)) {}
VerifiedMarkerPolicyRegistry::~VerifiedMarkerPolicyRegistry() noexcept(false) = default;
VerifiedMarkerPolicyRegistry::VerifiedMarkerPolicyRegistry(
    VerifiedMarkerPolicyRegistry&&) noexcept = default;
VerifiedMarkerPolicyRegistry& VerifiedMarkerPolicyRegistry::operator=(
    VerifiedMarkerPolicyRegistry&&) noexcept = default;

identity::SemanticContextBrand VerifiedMarkerPolicyRegistry::semanticContext() const noexcept {
  return impl->semanticContext;
}
const identity::ContextFingerprint& VerifiedMarkerPolicyRegistry::contextFingerprint()
    const noexcept {
  return impl->contextFingerprint;
}
const identity::Sha256Digest& VerifiedMarkerPolicyRegistry::configurationRevision() const noexcept {
  return impl->configurationRevision;
}
const MarkerShapeInventoryRevision& VerifiedMarkerPolicyRegistry::shapeInventoryRevision()
    const noexcept {
  return impl->shapeInventoryRevision;
}
const MarkerPolicyRegistryRevision& VerifiedMarkerPolicyRegistry::revision() const noexcept {
  return impl->revision;
}
zc::ArrayPtr<const MarkerPolicyEntry> VerifiedMarkerPolicyRegistry::entries() const noexcept {
  return impl->entries.asPtr();
}
zc::Maybe<const MarkerPolicy&> VerifiedMarkerPolicyRegistry::policy(
    identity::DefId marker) const noexcept {
  for (const auto& entry : impl->entries) {
    if (entry.marker == marker) return entry.policy;
  }
  return zc::none;
}

MarkerShapeInventoryBuildResult MarkerShapeInventoryBuilder::build(
    identity::SemanticContextBrand semanticContext,
    const identity::ContextFingerprint& contextFingerprint, identity::ModuleId diagnosticModule,
    zc::ArrayPtr<const MarkerShapeModuleInput> modules,
    const CheckerIdentityAuthority& identities) {
  if (!semanticContext.isValid()) { return buildReject(invalidContextInvariant(0)); }
  if (identities.module(diagnosticModule) == zc::none ||
      identities.semanticContext() != semanticContext ||
      modules.size() != identities.modules().size()) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, diagnosticModule, 0));
  }

  for (size_t slot = 0; slot < identities.modules().size(); ++slot) {
    const auto expected = identities.modules()[slot].module();
    size_t occurrences = 0;
    for (const auto& module : modules) {
      if (module.boundModule.module() == expected) { ++occurrences; }
    }
    if (occurrences != 1) {
      return buildReject(checkerInvariant(occurrences == 0
                                              ? CheckerInvariantKind::MissingRequiredFact
                                              : CheckerInvariantKind::AdditionalFact,
                                          diagnosticModule, static_cast<uint32_t>(slot)));
    }
  }

  struct EncodedShape final {
    InterfaceMarkerShapeFact fact;
    zc::Array<uint8_t> bytes;
  };
  zc::Vector<DirectInterfaceShape> directShapes;
  for (const auto& moduleInput : modules) {
    const auto module = moduleInput.boundModule.module();
    if (identities.module(module) == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
    }
    if (moduleInput.boundModule.semanticContext() != semanticContext ||
        moduleInput.boundModule.semanticFingerprint().digest() != contextFingerprint.digest() ||
        moduleInput.boundModule.bindings().semanticContext() != semanticContext ||
        moduleInput.boundModule.bindingSurface().sourceModule() != module ||
        !bindingInventoryMatches(moduleInput.boundModule, moduleInput.boundModule.bindings())) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, 0));
    }
    for (const auto& definition : moduleInput.boundModule.definitions().definitions()) {
      if (definition.record.kind() != identity::DefinitionKind::Interface) { continue; }
      auto authorityDefinition = identities.definition(definition.key);
      if (authorityDefinition == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            definition.node.value));
      }
      auto shape = inspectDirectInterface(
          moduleInput.boundModule.tree(), moduleInput.boundModule.bindings(),
          moduleInput.boundModule.definitions(), identities, definition, module);
      if (shape == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            definition.node.value));
      }
      ZC_IF_SOME(value, shape) {
        ZC_IF_SOME(entry, authorityDefinition) { value.interface = entry.handle(); }
        directShapes.add(zc::mv(value));
      }
    }
  }

  size_t expectedInterfaces = 0;
  for (const auto& module : identities.modules()) {
    for (const auto& definition : module.definitions().definitions()) {
      if (definition.record.kind() == identity::DefinitionKind::Interface) { ++expectedInterfaces; }
    }
  }
  if (directShapes.size() != expectedInterfaces) {
    return buildReject(checkerInvariant(directShapes.size() < expectedInterfaces
                                            ? CheckerInvariantKind::MissingRequiredFact
                                            : CheckerInvariantKind::AdditionalFact,
                                        diagnosticModule, 0));
  }

  // Reject an interface-parent cycle before classification. The readiness
  // fixpoint below only iterates interfaces that still need classification; an
  // interface that carries a member is pre-classified as Behavior and skipped,
  // so a cycle containing such an interface would never reach the fixpoint's
  // progressed==false guard and would be published. Check the parent graph
  // explicitly for a back edge so self inheritance and behavior-bearing cycles
  // fail closed exactly like marker-only cycles.
  auto parentIndex = [&](identity::DefId parent) -> size_t {
    for (size_t candidate = 0; candidate < directShapes.size(); ++candidate) {
      if (directShapes[candidate].interface == parent) { return candidate; }
    }
    return directShapes.size();
  };
  zc::Vector<bool> reached(directShapes.size());
  zc::Vector<bool> onStack(directShapes.size());
  for (size_t i = 0; i < directShapes.size(); ++i) {
    reached.add(false);
    onStack.add(false);
  }
  struct CycleFrame {
    size_t node;
    size_t nextParent;
  };
  for (size_t root = 0; root < directShapes.size(); ++root) {
    if (reached[root]) { continue; }
    zc::Vector<CycleFrame> stack;
    reached[root] = true;
    onStack[root] = true;
    stack.add(CycleFrame{root, 0});
    while (stack.size() > 0) {
      CycleFrame& frame = stack[stack.size() - 1];
      if (frame.nextParent >= directShapes[frame.node].parents.size()) {
        onStack[frame.node] = false;
        stack.resize(stack.size() - 1);
        continue;
      }
      const identity::DefId parent = directShapes[frame.node].parents[frame.nextParent];
      ++frame.nextParent;
      const size_t next = parentIndex(parent);
      if (next == directShapes.size()) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                            directShapes[frame.node].module,
                                            directShapes[frame.node].declaration.value));
      }
      if (onStack[next]) {
        return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact,
                                            directShapes[frame.node].module,
                                            directShapes[frame.node].declaration.value));
      }
      if (!reached[next]) {
        reached[next] = true;
        onStack[next] = true;
        stack.add(CycleFrame{next, 0});
      }
    }
  }

  zc::Vector<zc::Maybe<InterfaceMarkerShape>> classified(directShapes.size());
  for (size_t index = 0; index < directShapes.size(); ++index) {
    classified.add(directShapes[index].hasBehavior
                       ? zc::Maybe<InterfaceMarkerShape>(InterfaceMarkerShape::Behavior)
                       : zc::Maybe<InterfaceMarkerShape>());
  }
  size_t remaining = 0;
  for (const auto& shape : classified) {
    if (shape == zc::none) ++remaining;
  }
  while (remaining != 0) {
    bool progressed = false;
    for (size_t index = 0; index < directShapes.size(); ++index) {
      if (classified[index] != zc::none) continue;
      bool parentsReady = true;
      bool inheritedBehavior = false;
      for (const auto parent : directShapes[index].parents) {
        size_t parentIndex = directShapes.size();
        for (size_t candidate = 0; candidate < directShapes.size(); ++candidate) {
          if (directShapes[candidate].interface == parent) {
            parentIndex = candidate;
            break;
          }
        }
        if (parentIndex == directShapes.size()) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                              directShapes[index].module,
                                              directShapes[index].declaration.value));
        }
        if (classified[parentIndex] == zc::none) {
          parentsReady = false;
          break;
        }
        ZC_IF_SOME(parentShape, classified[parentIndex]) {
          inheritedBehavior = inheritedBehavior || parentShape == InterfaceMarkerShape::Behavior;
        }
      }
      if (!parentsReady) continue;
      classified[index] = inheritedBehavior ? InterfaceMarkerShape::Behavior
                          : directShapes[index].hasGenerics
                              ? InterfaceMarkerShape::GenericMarkerShape
                              : InterfaceMarkerShape::ClosedMarker;
      --remaining;
      progressed = true;
    }
    if (!progressed) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, diagnosticModule, 0));
    }
  }

  zc::Vector<EncodedShape> encodedShapes(directShapes.size());
  for (size_t index = 0; index < directShapes.size(); ++index) {
    auto definition = identities.definition(directShapes[index].interface);
    if (definition == zc::none || classified[index] == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                          directShapes[index].module,
                                          directShapes[index].declaration.value));
    }
    ZC_IF_SOME(definitionEntry, definition) {
      ZC_IF_SOME(shape, classified[index]) {
        identity::CanonicalEncoder encoder;
        definitionEntry.key().encode(encoder);
        encoder.encodeUint8(static_cast<uint8_t>(shape));
        encodedShapes.add(EncodedShape{
            InterfaceMarkerShapeFact{directShapes[index].interface, shape}, encoder.finish()});
      }
    }
  }

  basic::stableSort(encodedShapes.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.bytes.asPtr(), right.bytes.asPtr());
  });
  for (size_t index = 1; index < encodedShapes.size(); ++index) {
    if (sameBytes(encodedShapes[index - 1].bytes.asPtr(), encodedShapes[index].bytes.asPtr())) {
      return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                          diagnosticModule, static_cast<uint32_t>(index)));
    }
  }
  zc::Vector<zc::ArrayPtr<const uint8_t>> recordViews(encodedShapes.size());
  zc::Vector<InterfaceMarkerShapeFact> shapeFacts(encodedShapes.size());
  for (auto& shape : encodedShapes) {
    recordViews.add(shape.bytes.asPtr());
    shapeFacts.add(shape.fact);
  }
  auto revision =
      MarkerShapeInventoryRevision::computeFramed(contextFingerprint.digest(), recordViews.asPtr());
  if (revision == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, diagnosticModule, 0));
  }
  ZC_IF_SOME(value, revision) {
    return VerifiedMarkerShapeInventory(zc::heap<VerifiedMarkerShapeInventory::Impl>(
        semanticContext, contextFingerprint.clone(), zc::mv(value), zc::mv(shapeFacts)));
  }
  ZC_UNREACHABLE
}

MarkerPolicyRegistryBuildResult MarkerPolicyRegistryBuilder::build(
    identity::ModuleId diagnosticModule, const MarkerPolicyConfiguration& configuration,
    const VerifiedMarkerShapeInventory& shapeInventory,
    zc::ArrayPtr<const identity::ModuleId> authorizedPreludeModules,
    const CheckerIdentityAuthority& identities) {
  if (identities.module(diagnosticModule) == zc::none ||
      identities.semanticContext() != shapeInventory.semanticContext()) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, diagnosticModule, 0));
  }
  for (size_t index = 0; index < authorizedPreludeModules.size(); ++index) {
    if (identities.module(authorizedPreludeModules[index]) == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch,
                                          diagnosticModule, static_cast<uint32_t>(index)));
    }
    for (size_t previous = 0; previous < index; ++previous) {
      if (authorizedPreludeModules[previous] == authorizedPreludeModules[index]) {
        return buildReject(checkerInvariant(CheckerInvariantKind::AdditionalFact, diagnosticModule,
                                            static_cast<uint32_t>(index)));
      }
    }
  }
  const auto isPreludeOwned = [&](const identity::DefinitionKey& key) {
    auto definition = identities.definition(key);
    if (definition == zc::none) return false;
    ZC_IF_SOME(entry, definition) {
      for (const auto authorized : authorizedPreludeModules) {
        auto module = identities.module(authorized);
        if (module == zc::none) continue;
        ZC_IF_SOME(owner, module) {
          const auto recordedKey = entry.record().module().encode();
          const auto authorizedKey = owner.key().encode();
          if (sameBytes(recordedKey.asPtr(), authorizedKey.asPtr())) return true;
        }
      }
    }
    return false;
  };
  zc::Vector<MarkerPolicyEntry> entries(configuration.entries().size());
  zc::Vector<zc::Array<uint8_t>> records(configuration.entries().size());
  for (size_t index = 0; index < configuration.entries().size(); ++index) {
    const auto& configured = configuration.entries()[index];
    auto marker = identities.definition(configured.marker);
    if (marker == zc::none || !isPreludeOwned(configured.marker)) {
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                          diagnosticModule, static_cast<uint32_t>(index)));
    }
    identity::DefId markerId;
    ZC_IF_SOME(value, marker) { markerId = value.handle(); }
    auto shape = shapeInventory.shape(markerId);
    if (shape == zc::none || shape != InterfaceMarkerShape::ClosedMarker) {
      return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, diagnosticModule,
                                          static_cast<uint32_t>(index)));
    }
    zc::Vector<MarkerPolicyReferenceRequirement> references(
        configured.referenceRequirements.size());
    for (const auto& reference : configured.referenceRequirements) {
      zc::Maybe<identity::DefId> requiredId;
      ZC_IF_SOME(requiredMarker, reference.requiredMarker) {
        auto required = identities.definition(requiredMarker);
        if (required == zc::none || !isPreludeOwned(requiredMarker)) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                              diagnosticModule, static_cast<uint32_t>(index)));
        }
        ZC_IF_SOME(value, required) { requiredId = value.handle(); }
        ZC_IF_SOME(value, requiredId) {
          auto requiredShape = shapeInventory.shape(value);
          if (requiredShape == zc::none || requiredShape != InterfaceMarkerShape::ClosedMarker) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, diagnosticModule,
                                                static_cast<uint32_t>(index)));
          }
        }
      }
      references.add(MarkerPolicyReferenceRequirement{reference.mutability, zc::mv(requiredId)});
    }
    entries.add(MarkerPolicyEntry{
        markerId,
        MarkerPolicy{clonePlainVector(configured.structuralSubjects.asPtr()),
                     clonePlainVector(configured.builtinPrimitives.asPtr()), zc::mv(references),
                     clonePlainVector(configured.rawPointerMutabilities.asPtr())}});
    auto record = detail::encodePolicyConfigurationEntry(configured);
    if (record == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                          diagnosticModule, static_cast<uint32_t>(index)));
    }
    ZC_IF_SOME(value, record) { records.add(zc::mv(value)); }
  }
  zc::Vector<zc::ArrayPtr<const uint8_t>> recordViews(records.size());
  for (const auto& record : records) { recordViews.add(record.asPtr()); }
  auto revision = MarkerPolicyRegistryRevision::computeFramed(
      shapeInventory.contextFingerprint().digest(), configuration.revision(),
      shapeInventory.revision(), recordViews.asPtr());
  if (revision == zc::none) {
    return buildReject(
        checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, diagnosticModule, 0));
  }
  ZC_IF_SOME(value, revision) {
    return VerifiedMarkerPolicyRegistry(zc::heap<VerifiedMarkerPolicyRegistry::Impl>(
        shapeInventory.semanticContext(), shapeInventory.contextFingerprint().clone(),
        configuration.revision(), shapeInventory.revision(), zc::mv(value), zc::mv(entries)));
  }
  ZC_UNREACHABLE
}

}  // namespace zomlang::compiler::checker::signature
