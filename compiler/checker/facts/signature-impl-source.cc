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

namespace detail {
namespace {

/// \brief Hash key for one explicit marker `(marker, subject)` occurrence.
struct MarkerOccurrenceKey final {
  identity::DefId marker;
  identity::SemanticTypeId subject;

  bool operator==(const MarkerOccurrenceKey&) const noexcept = default;
  uint32_t hashCode() const noexcept { return zc::hashCode(marker, subject); }
};

// Only policy-provided evidence excludes an explicit implementation. Nominal
// types remain under the control of their owner even if every field is Copy.
bool builtinMarker(const SignatureFactsBuildInput& input, identity::DefId marker,
                   identity::SemanticTypeId subject) {
  using namespace type::semantic;
  const auto lookup = input.semanticTypes.get(subject);
  if (!lookup.is<type::SemanticTypeLookup>()) return false;
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_IF_SOME(policy, input.markerPolicies.policy(marker)) {
    if (data.is<PrimitiveTypeData>()) {
      return policy.builtinPrimitives.contains(data.get<PrimitiveTypeData>().kind);
    }
    if (data.is<RawPointerTypeData>()) {
      return policy.rawPointerMutabilities.contains(data.get<RawPointerTypeData>().mutability);
    }
    if (data.is<ReferenceTypeData>()) {
      const auto& reference = data.get<ReferenceTypeData>();
      for (const auto& rule : policy.referenceRequirements) {
        if (rule.mutability != reference.mutability) continue;
        ZC_IF_SOME(required, rule.requiredMarker) {
          return builtinMarker(input, required, reference.referent);
        }
        return true;
      }
    }
    const auto& allowed = policy.structuralSubjects;
    if (data.is<FunctionTypeData>()) return marker == input.copyMarker;
    if (data.is<FixedArrayTypeData>()) {
      return allowed.contains(MarkerStructuralSubject::FixedArray) &&
             builtinMarker(input, marker, data.get<FixedArrayTypeData>().element);
    }
    if (data.is<TupleTypeData>() && allowed.contains(MarkerStructuralSubject::Tuple)) {
      for (const auto element : data.get<TupleTypeData>().elements) {
        if (!builtinMarker(input, marker, element)) return false;
      }
      return true;
    }
    if (data.is<ObjectTypeData>() && allowed.contains(MarkerStructuralSubject::Object)) {
      for (const auto& field : data.get<ObjectTypeData>().fields) {
        if (!builtinMarker(input, marker, field.type)) return false;
      }
      return true;
    }
    if (data.is<UnionTypeData>() && allowed.contains(MarkerStructuralSubject::Union)) {
      for (const auto alternative : data.get<UnionTypeData>().alternatives) {
        if (!builtinMarker(input, marker, alternative)) return false;
      }
      return true;
    }
  }
  return false;
}

}  // namespace

zc::Maybe<SignatureFactsInvariantRejected> buildImplementationSignatures(
    const SignatureFactsBuildInput& input, zc::ArrayPtr<const identity::DefId> failedInterfaces,
    zc::Vector<SignatureSourceFailureRef>& sourceFailures,
    zc::Vector<BuiltImplHead>& builtImplHeads, zc::Vector<BuiltMarkerFact>& builtMarkerFacts) {
  const auto& tree = input.boundModule.tree();
  const auto module = input.boundModule.module();
  const auto interfaceFailed = [&](identity::DefId definition) {
    for (const auto failed : failedInterfaces) {
      if (failed == definition) return true;
    }
    return false;
  };
  const auto rejectImpl = [&](SignatureSourceDiagnostic code, ast::NodeId node,
                              identity::DefId interface, identity::SemanticTypeId subject,
                              zc::Maybe<identity::SourceSpan>&& previousSpan) {
    auto failure = signatureSourceFailure(code, input.boundModule, node, node);
    if (failure == zc::none) return false;
    auto& item = ZC_ASSERT_NONNULL(failure);
    item.arguments.add(SignatureSourceArgument(SignatureDefinitionDisplayArg{interface}));
    item.arguments.add(SignatureSourceArgument(SignatureTypeDisplayArg{subject}));
    item.previousImplSpan = zc::mv(previousSpan);
    sourceFailures.add(zc::mv(item));
    return true;
  };
  // Source order determines which occurrence owns a duplicate diagnostic.
  const auto impls = input.boundModule.definitions().impls();
  zc::Vector<size_t> order(impls.size());
  for (size_t index = 0; index < impls.size(); ++index) order.add(index);
  basic::stableSort(order.asPtr(), [&](size_t left, size_t right) {
    return impls[left].source.byteStart() < impls[right].source.byteStart();
  });
  // Index exact duplicates instead of scanning previously built facts. The
  // authority is canonical, so identical empty-body impls share one ImplId and
  // identical marker heads share one (marker, subject) key.
  zc::HashSet<identity::ImplId> emittedImplHeads;
  emittedImplHeads.reserve(impls.size());
  zc::HashMap<identity::ImplId, size_t> implDeclarationSpans;
  implDeclarationSpans.reserve(impls.size());
  zc::HashMap<MarkerOccurrenceKey, size_t> emittedMarkerOccurrences;
  emittedMarkerOccurrences.reserve(impls.size());
  zc::Vector<zc::Maybe<identity::SourceSpan>> previousSpans;
  for (auto index : order) {
    const auto& implementation = impls[index];
    if (!tree.contains(implementation.node)) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
    }
    const auto& syntax = tree.node(implementation.node);
    if (syntax.kind == ast::SyntaxKind::StandaloneImplDecl) {
      zc::Vector<identity::GenericParameterId> genericParameterIds;
      const ast::NodeId genericNode(syntax.payload.words[ast::kStandaloneImplDeclTypeParamsIdWord]);
      if (tree.contains(genericNode)) {
        const auto& generics = tree.node(genericNode);
        if (generics.kind != ast::SyntaxKind::GenericParams) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              implementation.node.value));
        }
        const ast::NodeList parameters{generics.payload.words[ast::kGenericParamsParamsFirstWord],
                                       generics.payload.words[ast::kGenericParamsParamsSizeWord]};
        if (!tree.contains(parameters) || parameters.size > UINT32_MAX) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              implementation.node.value));
        }
        for (const auto parameter : tree.list(parameters)) {
          auto identity = input.boundModule.definitions().genericParameterAt(parameter);
          if (identity == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                parameter.value));
          }
          ZC_IF_SOME(value, identity) { genericParameterIds.add(value); }
        }
      }
      SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                    genericParameterIds.asPtr(), sourceFailures, zc::none, zc::none,
                                    input.importedSignatures, false, &input.markerShapes);
      struct BuiltConstraint final {
        CanonicalConstraint constraint;
        zc::Array<uint8_t> record;
        identity::SemanticTypeId subject;
        identity::DefId interface;
      };
      zc::Vector<BuiltConstraint> builtConstraints;
      bool predicateRejected = false;
      const ast::NodeId whereClause(syntax.payload.words[ast::kStandaloneImplDeclWhereWord]);
      if (tree.contains(whereClause)) {
        const auto& whereSyntax = tree.node(whereClause);
        if (whereSyntax.kind != ast::SyntaxKind::WhereClause) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, whereClause.value));
        }
        const ast::NodeList predicates{whereSyntax.payload.words[ast::kWhereClausePredsFirstWord],
                                       whereSyntax.payload.words[ast::kWhereClausePredsSizeWord]};
        if (!tree.contains(predicates)) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, whereClause.value));
        }
        for (const auto predicate : tree.list(predicates)) {
          if (!tree.contains(predicate)) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, predicate.value));
          }
          const auto& predicateSyntax = tree.node(predicate);
          if (predicateSyntax.kind != ast::SyntaxKind::WherePred ||
              static_cast<ast::WhereBoundKind>(
                  predicateSyntax.payload.words[ast::kWherePredKindWord]) !=
                  ast::WhereBoundKind::Implements) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InvalidFact, module, predicate.value));
          }
          auto subject =
              typeBuilder.build(ast::NodeId(predicateSyntax.payload.words[ast::kWherePredTyWord]));
          const ast::NodeId boundNode(predicateSyntax.payload.words[ast::kWherePredBoundWord]);
          auto bound = typeBuilder.buildGenericBound(boundNode);
          if (subject == zc::none || bound == zc::none) {
            if (!sourceFailures.empty()) {
              predicateRejected = true;
              break;
            }
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                predicate.value));
          }
          identity::SemanticTypeId subjectType;
          InterfaceInstantiation interface{identity::DefId(),
                                           zc::Vector<identity::SemanticTypeId>()};
          ZC_IF_SOME(value, subject) { subjectType = value.type; }
          ZC_IF_SOME(value, bound) { interface = zc::mv(value); }
          const auto interfaceDefinition = interface.interface;
          if (interfaceFailed(interfaceDefinition)) {
            predicateRejected = true;
            break;
          }
          bool duplicateBound = false;
          for (const auto& prior : builtConstraints) {
            if (prior.subject == subjectType && prior.interface == interface.interface) {
              duplicateBound = true;
              break;
            }
          }
          if (duplicateBound) {
            auto failure =
                signatureSourceFailure(SignatureSourceDiagnostic::DuplicateInterfaceBound,
                                       input.boundModule, implementation.node, boundNode);
            if (failure == zc::none) {
              return buildReject(
                  checkerInvariant(CheckerInvariantKind::InvalidFact, module, boundNode.value));
            }
            ZC_IF_SOME(value, failure) {
              value.arguments.add(
                  SignatureSourceArgument(SignatureDefinitionDisplayArg{interface.interface}));
              sourceFailures.add(zc::mv(value));
            }
            predicateRejected = true;
            break;
          }
          auto shape = input.markerShapes.shape(interface.interface);
          if (shape == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                                predicate.value));
          }
          zc::Maybe<CanonicalConstraint> constraint;
          ZC_IF_SOME(value, shape) {
            if (value == InterfaceMarkerShape::GenericMarkerShape) {
              return buildReject(
                  checkerInvariant(CheckerInvariantKind::InvalidFact, module, predicate.value));
            }
            if (value == InterfaceMarkerShape::ClosedMarker) {
              if (!interface.arguments.empty()) {
                return buildReject(
                    checkerInvariant(CheckerInvariantKind::InvalidFact, module, predicate.value));
              }
              constraint = CanonicalConstraint(
                  MarkerConstraint{subjectType, interface.interface, Polarity::Positive});
            } else {
              constraint =
                  CanonicalConstraint(ImplementsConstraint{subjectType, zc::mv(interface)});
            }
          }
          ZC_IF_SOME(value, constraint) {
            auto record = SignatureFactsCanonicalCodec::encodeConstraint(
                value, input.boundModule.module(), input.identities, input.semanticTypes);
            if (record == zc::none) {
              return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                                  module, predicate.value));
            }
            ZC_IF_SOME(bytes, record) {
              builtConstraints.add(
                  BuiltConstraint{zc::mv(value), zc::mv(bytes), subjectType, interfaceDefinition});
            }
          }
        }
      }
      if (predicateRejected) { continue; }
      basic::stableSort(builtConstraints.asPtr(), [](const auto& left, const auto& right) {
        return lessBytes(left.record.asPtr(), right.record.asPtr());
      });
      zc::Vector<CanonicalConstraint> whereConstraints(builtConstraints.size());
      for (auto& constraint : builtConstraints) {
        whereConstraints.add(zc::mv(constraint.constraint));
      }
      const ast::NodeId interfaceNode(syntax.payload.words[ast::kStandaloneImplDeclInterfaceWord]);
      const auto interfaceFailureCount = sourceFailures.size();
      auto interfacePattern = typeBuilder.buildPatternInterface(interfaceNode);
      if (interfacePattern == zc::none) {
        if (sourceFailures.size() == interfaceFailureCount) {
          typeBuilder.recordInvalidInterfaceBound(interfaceNode);
        }
        if (!sourceFailures.empty()) continue;
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            implementation.node.value));
      }
      auto interfaceValue = typeBuilder.buildInterface(interfaceNode);
      auto self =
          typeBuilder.build(ast::NodeId(syntax.payload.words[ast::kStandaloneImplDeclForTyWord]));
      if (interfaceValue == zc::none || self == zc::none) {
        if (!sourceFailures.empty()) { continue; }
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            implementation.node.value));
      }
      identity::DefId interfaceDefinition;
      ZC_IF_SOME(value, interfaceValue) { interfaceDefinition = value.interface; }
      if (interfaceFailed(interfaceDefinition)) continue;
      auto markerShape = input.markerShapes.shape(interfaceDefinition);
      if (markerShape == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                            implementation.node.value));
      }
      bool markerOnlyTarget = false;
      ZC_IF_SOME(shape, markerShape) {
        if (shape == InterfaceMarkerShape::GenericMarkerShape) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              implementation.node.value));
        }
        markerOnlyTarget = shape == InterfaceMarkerShape::ClosedMarker;
      }
      if (markerOnlyTarget) {
        auto failure =
            signatureSourceFailure(SignatureSourceDiagnostic::MarkerInterfaceRequiresBodylessImpl,
                                   input.boundModule, implementation.node, interfaceNode);
        if (failure == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              implementation.node.value));
        }
        ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
        continue;
      }
      struct BuiltAssociatedBinding final {
        AssociatedTypeBindingData binding;
        zc::Array<uint8_t> key;
      };
      zc::Vector<BuiltAssociatedBinding> builtAssociatedBindings;
      const ast::NodeId membersNode(syntax.payload.words[ast::kStandaloneImplDeclMembersIdWord]);
      if (!tree.contains(membersNode) ||
          tree.node(membersNode).kind != ast::SyntaxKind::ClassMemberList) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      const auto& membersSyntax = tree.node(membersNode);
      const ast::NodeList members{
          membersSyntax.payload.words[ast::kClassMemberListMembersFirstWord],
          membersSyntax.payload.words[ast::kClassMemberListMembersSizeWord]};
      if (!tree.contains(members)) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, membersNode.value));
      }
      struct InterfaceAssociatedMember final {
        identity::DefId definition;
        identity::SemanticIdentifier name;
        bool isGeneric;
        bool hasDefault;
      };
      zc::Vector<InterfaceAssociatedMember> interfaceAssociatedMembers;
      {
        // The impl head names the interface by a NamedTypeExpr; resolve it to
        // the InterfaceDecl declaration node and enumerate its directly
        // declared associated types. The interface is usually local, but a
        // coherence cross-module case implements an imported interface, whose
        // AST lives in the owning module's retained bound view. Impl
        // assignments are absent from binding metadata, so a metadata scope
        // walk cannot find them.
        const CheckerBoundModuleView* interfaceModule = nullptr;
        zc::Maybe<ast::NodeId> interfaceDeclNode;
        for (const auto& candidateModule : input.identities.modules()) {
          for (const auto& candidate : candidateModule.definitions().definitions()) {
            if (candidate.definition != interfaceDefinition ||
                !candidateModule.tree().contains(candidate.node) ||
                candidateModule.tree().node(candidate.node).kind !=
                    ast::SyntaxKind::InterfaceDecl) {
              continue;
            }
            if (interfaceModule != nullptr) {
              return buildReject(checkerInvariant(CheckerInvariantKind::AdditionalFact, module,
                                                  implementation.node.value));
            }
            interfaceModule = &candidateModule;
            interfaceDeclNode = candidate.node;
          }
        }
        if (interfaceModule == nullptr || interfaceDeclNode == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              implementation.node.value));
        }
        const ast::Tree& interfaceTree = interfaceModule->tree();
        const ast::NodeId interfaceMembers(interfaceTree.node(ZC_ASSERT_NONNULL(interfaceDeclNode))
                                               .payload.words[ast::kInterfaceDeclMembersIdWord]);
        if (interfaceTree.contains(interfaceMembers) &&
            interfaceTree.node(interfaceMembers).kind == ast::SyntaxKind::ClassMemberList) {
          const ast::NodeList interfaceMemberList{
              interfaceTree.node(interfaceMembers)
                  .payload.words[ast::kClassMemberListMembersFirstWord],
              interfaceTree.node(interfaceMembers)
                  .payload.words[ast::kClassMemberListMembersSizeWord]};
          if (interfaceTree.contains(interfaceMemberList)) {
            for (const auto interfaceMember : interfaceTree.list(interfaceMemberList)) {
              if (!interfaceTree.contains(interfaceMember) ||
                  interfaceTree.node(interfaceMember).kind != ast::SyntaxKind::AssociatedTypeDecl) {
                continue;
              }
              const auto& associatedNode = interfaceTree.node(interfaceMember);
              auto associatedDefinition =
                  interfaceModule->definitions().definitionAt(interfaceMember);
              const auto associatedNameId =
                  ast::IdentId(associatedNode.payload.words[ast::kAssociatedTypeDeclNameWord]);
              auto associatedName =
                  identity::SemanticIdentifier::fromSource(interfaceTree.ident(associatedNameId));
              if (associatedDefinition == zc::none || associatedName == zc::none) {
                return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact,
                                                    module, interfaceMember.value));
              }
              const ast::NodeId associatedTypeParams(
                  associatedNode.payload.words[ast::kAssociatedTypeDeclTypeParamsIdWord]);
              interfaceAssociatedMembers.add(InterfaceAssociatedMember{
                  ZC_ASSERT_NONNULL(associatedDefinition),
                  zc::mv(ZC_ASSERT_NONNULL(associatedName)),
                  interfaceTree.contains(associatedTypeParams),
                  interfaceTree.contains(ast::NodeId(
                      associatedNode.payload.words[ast::kAssociatedTypeDeclDefaultTyWord]))});
            }
          }
        }
      }
      for (const auto member : tree.list(members)) {
        if (!tree.contains(member)) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, member.value));
        }
        const auto& memberSyntax = tree.node(member);
        if (memberSyntax.kind != ast::SyntaxKind::AssociatedTypeDecl) continue;
        const auto assignedName =
            ast::IdentId(memberSyntax.payload.words[ast::kAssociatedTypeDeclNameWord]);
        auto assignedIdentifier =
            identity::SemanticIdentifier::fromSource(tree.ident(assignedName));
        if (assignedIdentifier == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::InvalidFact, module, member.value));
        }
        const auto& assignedIdentifierValue = ZC_ASSERT_NONNULL(assignedIdentifier);
        const InterfaceAssociatedMember* matched = nullptr;
        for (const auto& interfaceAssociated : interfaceAssociatedMembers) {
          if (interfaceAssociated.name == assignedIdentifierValue) {
            matched = &interfaceAssociated;
            break;
          }
        }
        if (matched == nullptr) {
          auto failure =
              signatureSourceFailure(SignatureSourceDiagnostic::ImplAssociatedTypeNotMember,
                                     input.boundModule, implementation.node, member);
          if (failure == zc::none) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, member.value));
          }
          ZC_IF_SOME(value, failure) {
            value.arguments.add(SignatureSourceArgument(
                SignatureIdentifierDisplayArg{zc::mv(ZC_ASSERT_NONNULL(assignedIdentifier))}));
            value.arguments.add(
                SignatureSourceArgument(SignatureDefinitionDisplayArg{interfaceDefinition}));
            sourceFailures.add(zc::mv(value));
          }
          continue;
        }
        if (matched->isGeneric) {
          // Generic associated type (GAT) assignments are a later contract;
          // close the grammatically admitted form on the source rail rather
          // than aborting with an invariant.
          auto failure = signatureSourceFailure(
              SignatureSourceDiagnostic::ImplGenericAssociatedTypeUnsupported, input.boundModule,
              implementation.node, member);
          if (failure == zc::none) {
            return buildReject(
                checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module, member.value));
          }
          sourceFailures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
          continue;
        }
        const ast::NodeId target(memberSyntax.payload.words[ast::kAssociatedTypeDeclDefaultTyWord]);
        auto targetType = typeBuilder.buildAssociatedBinding(target, ZC_ASSERT_NONNULL(self).type);
        if (targetType == zc::none) {
          if (!sourceFailures.empty()) { continue; }
          return buildReject(
              checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, member.value));
        }
        identity::SemanticTypeId type;
        ZC_IF_SOME(value, targetType) { type = value.type; }
        auto associatedEntry = input.identities.definition(matched->definition);
        if (associatedEntry == zc::none) {
          return buildReject(
              checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module, member.value));
        }
        ZC_IF_SOME(value, associatedEntry) {
          identity::CanonicalEncoder encoder;
          value.key().encode(encoder);
          builtAssociatedBindings.add(BuiltAssociatedBinding{
              AssociatedTypeBindingData{matched->definition, type}, encoder.finish()});
        }
      }
      if (!sourceFailures.empty()) { continue; }
      for (const auto& required : interfaceAssociatedMembers) {
        if (required.isGeneric || required.hasDefault) { continue; }
        bool assigned = false;
        for (const auto& binding : builtAssociatedBindings) {
          if (binding.binding.associated == required.definition) {
            assigned = true;
            break;
          }
        }
        if (!assigned) {
          auto failure =
              signatureSourceFailure(SignatureSourceDiagnostic::ImplMissingAssociatedType,
                                     input.boundModule, implementation.node, implementation.node);
          if (failure == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::InputReceiptMismatch, module,
                                                implementation.node.value));
          }
          ZC_IF_SOME(value, failure) {
            value.arguments.add(
                SignatureSourceArgument(SignatureDefinitionDisplayArg{required.definition}));
            value.arguments.add(
                SignatureSourceArgument(SignatureDefinitionDisplayArg{interfaceDefinition}));
            sourceFailures.add(zc::mv(value));
          }
        }
      }
      if (!sourceFailures.empty()) { continue; }
      basic::stableSort(builtAssociatedBindings.asPtr(), [](const auto& left, const auto& right) {
        return lessBytes(left.key.asPtr(), right.key.asPtr());
      });
      for (size_t index = 1; index < builtAssociatedBindings.size(); ++index) {
        if (sameBytes(builtAssociatedBindings[index - 1].key.asPtr(),
                      builtAssociatedBindings[index].key.asPtr())) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              implementation.node.value));
        }
      }
      zc::Vector<AssociatedTypeBindingData> associatedBindings(builtAssociatedBindings.size());
      for (auto& binding : builtAssociatedBindings) { associatedBindings.add(binding.binding); }
      PatternInterfaceInstantiation patternInterface{interfaceDefinition,
                                                     zc::Vector<TypeKeyPattern>()};
      ZC_IF_SOME(value, interfacePattern) { patternInterface = zc::mv(value); }
      BuiltSourceType selfValue{identity::SemanticTypeId(),
                                TypeKeyPattern::primitive(PrimitiveKind::Unit)};
      ZC_IF_SOME(value, self) { selfValue = zc::mv(value); }
      // Exact duplicate implementation identities cannot enter a verified
      // signature set. Report the later source declaration as ZOM4017 with the
      // earlier declaration attached as PreviousImplHere.
      if (emittedImplHeads.contains(implementation.authority)) {
        zc::Maybe<identity::SourceSpan> previousSpan;
        ZC_IF_SOME(slot, implDeclarationSpans.find(implementation.authority)) {
          if (previousSpans[slot] != zc::none) {
            previousSpan = ZC_ASSERT_NONNULL(previousSpans[slot]).clone();
          }
        }
        if (!rejectImpl(SignatureSourceDiagnostic::ConflictingImpl, implementation.node,
                        interfaceDefinition, selfValue.type, zc::mv(previousSpan))) {
          return buildReject(checkerInvariant(CheckerInvariantKind::InvalidFact, module,
                                              implementation.node.value));
        }
        continue;
      }
      ImplPattern completePattern{zc::mv(patternInterface), selfValue.pattern.clone()};
      auto patternKey =
          SignatureFactsCanonicalCodec::makeImplPatternKey(completePattern, input.identities);
      auto head = typeHead(selfValue.type, input.semanticTypes);
      if (patternKey == zc::none || head == zc::none) {
        return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, module,
                                            implementation.node.value));
      }
      zc::Maybe<ImplPatternKey> retainedPattern;
      ZC_IF_SOME(value, patternKey) { retainedPattern = zc::mv(value); }
      zc::Maybe<CanonicalTypeHead> retainedHead;
      ZC_IF_SOME(value, head) { retainedHead = zc::mv(value); }
      zc::Vector<identity::GenericParameterKey> genericParameterKeys(genericParameterIds.size());
      for (const auto parameter : genericParameterIds) {
        auto entry = input.identities.genericParameter(parameter);
        if (entry == zc::none) {
          return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                              implementation.node.value));
        }
        ZC_IF_SOME(value, entry) { genericParameterKeys.add(value.key().clone()); }
      }
      ZC_IF_SOME(patternValue, retainedPattern) {
        ZC_IF_SOME(headValue, retainedHead) {
          ImplHead implHead{implementation.authority,
                            zc::mv(patternValue),
                            selfValue.type,
                            zc::mv(headValue),
                            zc::mv(genericParameterKeys),
                            zc::mv(whereConstraints),
                            syntax.payload.words[ast::kStandaloneImplDeclIsUnsafeWord] != 0
                                ? ImplSafety::UnsafeAssertion
                                : ImplSafety::Safe,
                            zc::mv(associatedBindings),
                            implementation.source.clone()};
          auto record = SignatureFactsCanonicalCodec::encodeImplHead(implHead, input.identities,
                                                                     input.semanticTypes);
          if (record == zc::none) {
            return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch,
                                                module, implementation.node.value));
          }
          ZC_IF_SOME(value, record) {
            builtImplHeads.add(BuiltImplHead{zc::mv(implHead), zc::mv(value)});
            emittedImplHeads.insert(implementation.authority);
            previousSpans.add(zc::Maybe<identity::SourceSpan>(implementation.source.clone()));
            implDeclarationSpans.insert(implementation.authority, previousSpans.size() - 1);
          }
        }
      }
      continue;
    }
    if (syntax.kind != ast::SyntaxKind::MarkerImpl) {
      return buildReject(
          checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
    }
    SourceTypeBuilder typeBuilder(input.boundModule, input.identities, input.semanticTypes,
                                  zc::ArrayPtr<const identity::GenericParameterId>(),
                                  sourceFailures, zc::none, zc::none, input.importedSignatures,
                                  false, &input.markerShapes);
    const ast::NodeId markerPath(syntax.payload.words[ast::kMarkerImplMarkerPathWord]);
    auto markerDefinition = typeBuilder.buildMarkerImplInterface(markerPath);
    auto self = typeBuilder.build(ast::NodeId(syntax.payload.words[ast::kMarkerImplForTyWord]));
    if (markerDefinition == zc::none || self == zc::none) {
      if (!sourceFailures.empty()) { continue; }
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                          implementation.node.value));
    }
    identity::DefId marker;
    ZC_IF_SOME(value, markerDefinition) { marker = value; }
    if (interfaceFailed(marker)) continue;
    auto markerShape = input.markerShapes.shape(marker);
    if (markerShape == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::MissingRequiredFact, module,
                                          implementation.node.value));
    }
    bool behaviorTarget = false;
    ZC_IF_SOME(shape, markerShape) {
      if (shape == InterfaceMarkerShape::GenericMarkerShape) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      behaviorTarget = shape == InterfaceMarkerShape::Behavior;
    }
    if (behaviorTarget) {
      auto failure =
          signatureSourceFailure(SignatureSourceDiagnostic::BehaviorInterfaceRequiresImplBody,
                                 input.boundModule, implementation.node, markerPath);
      if (failure == zc::none) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      ZC_IF_SOME(value, failure) { sourceFailures.add(zc::mv(value)); }
      continue;
    }
    const bool negated = syntax.payload.words[ast::kMarkerImplIsNegatedWord] != 0;
    const bool unsafe = syntax.payload.words[ast::kMarkerImplIsUnsafeWord] != 0;
    const auto subject = ZC_ASSERT_NONNULL(self).type;
    zc::Maybe<SignatureSourceDiagnostic> diagnostic;
    if (negated && unsafe) {
      diagnostic = SignatureSourceDiagnostic::NegativeMarkerImplCannotBeUnsafe;
    } else if (!negated && !unsafe) {
      diagnostic = SignatureSourceDiagnostic::PositiveMarkerImplRequiresUnsafe;
    } else if (builtinMarker(input, marker, subject)) {
      diagnostic = SignatureSourceDiagnostic::ExplicitImplConflictsWithBuiltinMarker;
    }
    ZC_IF_SOME(code, diagnostic) {
      auto failure =
          signatureSourceFailure(code, input.boundModule, implementation.node, implementation.node);
      if (failure == zc::none) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      sourceFailures.add(zc::mv(ZC_ASSERT_NONNULL(failure)));
      continue;
    }
    // Chapter 22.2: a marker impl is local when the marker itself is declared
    // here or the alias-normalized outer head is a nominal declared here. Any
    // other outer head (primitive, tuple, reference, parameter, ...) is
    // non-local even when it nests a local type.
    bool orphan = false;
    if (input.boundModule.definitions().indexOf(marker) == zc::none) {
      auto head = typeHead(subject, input.semanticTypes);
      if (head == zc::none) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      const auto& shape = ZC_ASSERT_NONNULL(head).variant();
      if (!shape.is<NominalTypeHead>() ||
          input.boundModule.definitions().indexOf(shape.get<NominalTypeHead>().definition) ==
              zc::none) {
        orphan = true;
      }
    }
    if (orphan) {
      zc::Maybe<identity::SourceSpan> noPrevious;
      if (!rejectImpl(SignatureSourceDiagnostic::OrphanImpl, implementation.node, marker, subject,
                      zc::mv(noPrevious))) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      continue;
    }
    const MarkerOccurrenceKey occurrence{marker, subject};
    if (emittedMarkerOccurrences.find(occurrence) != zc::none) {
      zc::Maybe<identity::SourceSpan> previousSpan;
      ZC_IF_SOME(slot, emittedMarkerOccurrences.find(occurrence)) {
        if (previousSpans[slot] != zc::none) {
          previousSpan = ZC_ASSERT_NONNULL(previousSpans[slot]).clone();
        }
      }
      if (!rejectImpl(SignatureSourceDiagnostic::ConflictingImpl, implementation.node, marker,
                      subject, zc::mv(previousSpan))) {
        return buildReject(
            checkerInvariant(CheckerInvariantKind::InvalidFact, module, implementation.node.value));
      }
      continue;
    }
    zc::Maybe<identity::SourceSpan> declarationSpan = implementation.source.clone();
    MarkerFact markerFact{
        MarkerFactKey{marker, subject}, negated ? Polarity::Negative : Polarity::Positive,
        MarkerEvidence(ExplicitMarkerEvidence{implementation.authority}), zc::mv(declarationSpan)};
    auto record = SignatureFactsCanonicalCodec::encodeMarkerFact(markerFact, input.identities,
                                                                 input.semanticTypes);
    if (record == zc::none) {
      return buildReject(checkerInvariant(CheckerInvariantKind::CanonicalCodecMismatch, module,
                                          implementation.node.value));
    }
    ZC_IF_SOME(value, record) {
      builtMarkerFacts.add(BuiltMarkerFact{zc::mv(markerFact), zc::mv(value)});
      previousSpans.add(zc::Maybe<identity::SourceSpan>(implementation.source.clone()));
      emittedMarkerOccurrences.insert(occurrence, previousSpans.size() - 1);
    }
  }
  return zc::none;
}

}  // namespace detail

}  // namespace zomlang::compiler::checker::signature
