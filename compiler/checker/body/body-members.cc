// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {

/// \brief Builds the zero-argument nominal data naming a closed nominal
/// definition. Used by the `this` and destructor field shapes, whose method
/// and destructor receivers stay on the closed-nominal capability rails.
type::semantic::NominalTypeData closedNominalData(identity::DefId definition) {
  return type::semantic::NominalTypeData{definition, zc::Vector<identity::SemanticTypeId>{}};
}

/// \brief Interns the parametric self type of a generic nominal: one
/// `TypeParameter` argument per declared generic parameter, in declaration
/// order. A method body reasons over these open type variables; a closed
/// nominal has no parameters and collapses to the zero-argument nominal.
zc::Maybe<identity::SemanticTypeId> parametricSelfType(const BodyCheckingInput& input,
                                                       identity::DefId ownerDefinition) {
  const signature::NominalSignature* nominalSignature = nullptr;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ownerDefinition ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != nullptr) { return zc::none; }
    nominalSignature = &signature.payload.variant().get<signature::NominalSignature>();
  }
  if (nominalSignature == nullptr) { return zc::none; }
  zc::Vector<identity::SemanticTypeId> arguments;
  for (const auto& generic : nominalSignature->genericParameters) {
    auto admitted = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(type::semantic::TypeParameterTypeData{generic.parameter.clone()}));
    if (!admitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
    auto interned =
        input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
    if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
    arguments.add(interned.get<type::SemanticTypeInterned>().id);
  }
  auto selfAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::NominalTypeData{ownerDefinition, zc::mv(arguments)}));
  if (!selfAdmitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto selfInterned =
      input.semanticTypes.intern(zc::mv(selfAdmitted).get<type::semantic::CanonicalTypeData>());
  if (!selfInterned.is<type::SemanticTypeInterned>()) { return zc::none; }
  return selfInterned.get<type::SemanticTypeInterned>().id;
}

zc::Maybe<NominalFieldShape> nominalFieldShape(const BodyCheckingInput& input,
                                               const type::semantic::NominalTypeData& instantiated,
                                               zc::StringPtr propertyName) {
  zc::Maybe<identity::DefId> field;
  const signature::NominalSignature* nominalSignature = nullptr;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != instantiated.definition ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != nullptr) return zc::none;
    nominalSignature = &signature.payload.variant().get<signature::NominalSignature>();
  }
  if (nominalSignature == nullptr) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, instantiated.definition)) {
      if (!imported.payload.variant().is<signature::NominalSignature>()) return zc::none;
      nominalSignature = &imported.payload.variant().get<signature::NominalSignature>();
    }
  }
  if (nominalSignature == nullptr) return zc::none;
  for (const auto candidate : nominalSignature->fields) {
    bool nameMatches = false;
    for (const auto& definition : input.boundModule.definitions().definitions()) {
      if (definition.definition == candidate && definition.record.name() == propertyName) {
        nameMatches = true;
        break;
      }
    }
    if (!nameMatches) {
      ZC_IF_SOME(entry, input.identities.definition(candidate)) {
        nameMatches = entry.record().name() == propertyName;
      }
    }
    if (!nameMatches) continue;
    if (field != zc::none) return zc::none;
    field = candidate;
  }
  if (field == zc::none) return zc::none;

  auto collectFieldSignature = [&](const signature::SemanticSignature& signature) {
    if (signature.definition != ZC_ASSERT_NONNULL(field) ||
        !signature.payload.variant().is<signature::ValueSignature>() ||
        !signature.scope.variant().is<signature::MemberSignatureScope>()) {
      return false;
    }
    const auto& scope = signature.scope.variant().get<signature::MemberSignatureScope>();
    if (scope.owner != instantiated.definition) return false;
    return true;
  };
  zc::Maybe<identity::SemanticTypeId> fieldType;
  bool fieldMutable = false;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (!collectFieldSignature(signature)) continue;
    if (fieldType != zc::none) return zc::none;
    const auto& value = signature.payload.variant().get<signature::ValueSignature>();
    fieldType = value.type;
    fieldMutable = value.mutability == signature::Mutability::Mutable;
  }
  if (fieldType == zc::none) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, ZC_ASSERT_NONNULL(field))) {
      if (collectFieldSignature(imported)) {
        const auto& value = imported.payload.variant().get<signature::ValueSignature>();
        fieldType = value.type;
        fieldMutable = value.mutability == signature::Mutability::Mutable;
      }
    }
  }
  ZC_IF_SOME(definition, field) {
    ZC_IF_SOME(declaredType, fieldType) {
      // A closed nominal carries zero parameters and zero arguments, so the
      // substitution list is empty and substituteType re-interns the declared
      // field type to its original id. A ground generic instantiation maps each
      // parameter positionally to its argument and yields the substituted type.
      zc::Vector<type::semantic::TypeSubstitution> substitutions;
      if (!signature::nominalTypeSubstitutions(input.identities, instantiated.definition,
                                               *nominalSignature, instantiated, substitutions)) {
        return zc::none;
      }
      // A method body resolves `this.field` against the open parametric self,
      // whose argument at each position is that same declared type parameter;
      // that produces an identity binding (T -> T) which the substitution walker
      // would expand into itself forever. An identity binding changes nothing,
      // so drop it and let the open declared type stand. A ground instantiation
      // never has a type-parameter argument, so no ground binding is removed.
      zc::Vector<type::semantic::TypeSubstitution> effectiveSubstitutions;
      for (const auto& mapping : substitutions) {
        auto argumentLookup = input.semanticTypes.get(mapping.argument);
        if (argumentLookup.is<type::SemanticTypeLookup>()) {
          const auto& argumentData = argumentLookup.get<type::SemanticTypeLookup>().data();
          if (argumentData.is<type::semantic::TypeParameterTypeData>() &&
              argumentData.get<type::semantic::TypeParameterTypeData>().parameter ==
                  mapping.parameter) {
            continue;
          }
        }
        effectiveSubstitutions.add(
            type::semantic::TypeSubstitution{mapping.parameter.clone(), mapping.argument});
      }
      auto substituted = type::semantic::substituteType(input.semanticTypes, declaredType,
                                                        effectiveSubstitutions.asPtr());
      if (!substituted.template is<identity::SemanticTypeId>()) return zc::none;
      return NominalFieldShape{definition, substituted.template get<identity::SemanticTypeId>(),
                               fieldMutable};
    }
  }
  return zc::none;
}

/// \brief Reads a variant's resolved discriminant as the u64 this slice admits.
///
/// The declaring module resolved it: a written value for `A = 10`, the
/// zero-based source order otherwise. A value that is negative or wider than
/// u64 is outside the admitted slice and declines the shape.
zc::Maybe<uint64_t> resolvedVariantDiscriminant(
    const signature::EnumVariantDiscriminant& discriminant) {
  if (discriminant.value.magnitude.size() > 8 ||
      discriminant.value.sign != signature::IntegerSign::NonNegative) {
    return zc::none;
  }
  uint64_t value = 0;
  for (const uint8_t byte : discriminant.value.magnitude.asPtr()) { value = (value << 8) | byte; }
  return value;
}

/// \brief Resolves a definition's signature from the requester's imported view.
///
/// A definition the requester imported by name belongs to the module's lookup
/// surface; a definition reached only through another published signature (an
/// enum variant, a field) belongs to its support surface. Both are published
/// facts of the imported module, so a cross-module reference must consult both
/// before concluding the definition is unpublished.
zc::Maybe<const signature::SemanticSignature&> importedDefinitionSignature(
    const BodyCheckingInput& input, identity::DefId definition) {
  ZC_IF_SOME(value, input.importedSignatures.lookupDefinition(definition)) { return value; }
  return input.importedSignatures.supportDefinition(definition);
}

/// \brief Interns the closed nominal type of a resolved enum definition.
///
/// Returns none when the semantic type store cannot canonicalize the nominal
/// type, which leaves every caller on the checker invariant.
zc::Maybe<identity::SemanticTypeId> internEnumNominalType(const BodyCheckingInput& input,
                                                          identity::DefId enumDefinition) {
  auto admitted = input.semanticTypes.canonicalizeClosed(
      type::semantic::TypeData(type::semantic::NominalTypeData{enumDefinition, {}}));
  if (!admitted.is<type::semantic::CanonicalTypeData>()) return zc::none;
  auto interned =
      input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) return zc::none;
  return zc::Maybe<identity::SemanticTypeId>(interned.get<type::SemanticTypeInterned>().id);
}

/// \brief Resolves a qualified enum variant access `Enum::Variant`. The base
/// identifier must resolve to an enum definition and the member must name a
/// unit variant (empty payload) of that enum. The enum type is interned as a
/// closed nominal type.
zc::Maybe<EnumVariantValueShape> enumVariantValueShape(const BodyCheckingInput& input,
                                                       ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Qualified) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto baseDefinition = resolvedDefinition(input.boundModule.bindings(), object);
  if (baseDefinition == zc::none) return zc::none;
  const auto enumDefId = ZC_ASSERT_NONNULL(baseDefinition);
  // The enum may live in another module. Its kind, its variant identities, and
  // each variant's resolved discriminant come from the session-wide identity
  // authority and the requester's verified imported view, never from a local
  // declaration scan, which sees only this module's definitions.
  auto enumRecord = input.identities.definition(enumDefId);
  if (enumRecord == zc::none) return zc::none;
  bool baseIsEnum = false;
  ZC_IF_SOME(record, enumRecord) {
    baseIsEnum = record.record().kind() == identity::DefinitionKind::Enum;
  }
  if (!baseIsEnum) return zc::none;
  const auto propertyName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<const signature::NominalSignature&> nominalSignature;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != enumDefId ||
        !signature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    if (nominalSignature != zc::none) return zc::none;
    nominalSignature = signature.payload.variant().get<signature::NominalSignature>();
  }
  if (nominalSignature == zc::none) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, enumDefId)) {
      if (!imported.payload.variant().is<signature::NominalSignature>()) return zc::none;
      nominalSignature = imported.payload.variant().get<signature::NominalSignature>();
    }
  }
  if (nominalSignature == zc::none) return zc::none;
  zc::Maybe<identity::DefId> variant;
  ZC_IF_SOME(nominal, nominalSignature) {
    for (const auto candidate : nominal.variants) {
      auto candidateRecord = input.identities.definition(candidate);
      if (candidateRecord == zc::none) return zc::none;
      ZC_IF_SOME(entry, candidateRecord) {
        if (entry.record().name() != propertyName) continue;
        if (entry.record().kind() != identity::DefinitionKind::EnumVariant) return zc::none;
        if (variant != zc::none) return zc::none;
        variant = candidate;
      }
    }
  }
  if (variant == zc::none) return zc::none;
  // A unit variant (empty payload) is the only admitted shape in this slice,
  // and its discriminant is the value the declaring module resolved: the
  // written literal for `Red = 10`, the zero-based source order otherwise. The
  // canonical variant list is sorted by identity digest, so the source order is
  // not recoverable here and must not be guessed.
  zc::Maybe<uint64_t> discriminantValue;
  auto takeVariantSignature = [&](const signature::EnumVariantSignature& variantSignature) -> bool {
    if (variantSignature.payload.size() != 0) return false;
    auto resolved = resolvedVariantDiscriminant(variantSignature.discriminant);
    if (resolved == zc::none) return false;
    if (discriminantValue != zc::none) return false;
    discriminantValue = ZC_ASSERT_NONNULL(resolved);
    return true;
  };
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(variant) ||
        !signature.payload.variant().is<signature::EnumVariantSignature>()) {
      continue;
    }
    if (!takeVariantSignature(signature.payload.variant().get<signature::EnumVariantSignature>())) {
      return zc::none;
    }
  }
  if (discriminantValue == zc::none) {
    ZC_IF_SOME(imported, importedDefinitionSignature(input, ZC_ASSERT_NONNULL(variant))) {
      if (!imported.payload.variant().is<signature::EnumVariantSignature>()) return zc::none;
      if (!takeVariantSignature(
              imported.payload.variant().get<signature::EnumVariantSignature>())) {
        return zc::none;
      }
    }
  }
  if (discriminantValue == zc::none) return zc::none;
  uint64_t discriminant = 0;
  ZC_IF_SOME(value, discriminantValue) { discriminant = value; }
  ZC_IF_SOME(enumType, internEnumNominalType(input, enumDefId)) {
    return EnumVariantValueShape{enumType, ZC_ASSERT_NONNULL(variant), discriminant, {}};
  }
  return zc::none;
}

/// \brief Resolves an enum tuple-variant construction `Enum::Variant(args)`.
/// The node must be a CallExpression whose callee is a qualified member access
/// naming a tuple variant (non-empty payload) of an enum definition. The enum
/// type is interned as a closed nominal type.
zc::Maybe<OwnerLocalFieldShape> ownerLocalFieldShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto binding = resolvedOwnerLocal(input.boundModule.bindings(), object);
  const auto receiverType = ownerLocalReferenceType(input, object, nodeTypes);
  if (binding == zc::none || receiverType == zc::none) return zc::none;

  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverType));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto& nominalType = typeData.get<type::semantic::NominalTypeData>();

  auto field = nominalFieldShape(
      input, nominalType,
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) return zc::none;
  ZC_IF_SOME(local, binding) {
    ZC_IF_SOME(type, receiverType) {
      ZC_IF_SOME(member, field) {
        return OwnerLocalFieldShape{
            local, type, member.definition, member.type,
            member.mutableField && isMutableOwnerLocal(input.boundModule, object)};
      }
    }
  }
  ZC_UNREACHABLE
}

zc::Maybe<ParameterFieldShape> parameterFieldShape(
    const BodyCheckingInput& input, ast::NodeId node,
    zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const auto parameter = resolvedCallableParameter(input.boundModule.bindings(), object);
  if (parameter == zc::none) return zc::none;
  auto receiverType = callableParameterReferenceType(input, object);
  if (receiverType == zc::none) return zc::none;

  auto lookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverType));
  if (!lookup.is<type::SemanticTypeLookup>()) return zc::none;
  const auto& typeData = lookup.get<type::SemanticTypeLookup>().data();
  if (!typeData.is<type::semantic::NominalTypeData>()) return zc::none;
  const auto& nominalType = typeData.get<type::semantic::NominalTypeData>();

  auto field = nominalFieldShape(
      input, nominalType,
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) return zc::none;
  (void)nodeTypes;
  ZC_IF_SOME(param, parameter) {
    ZC_IF_SOME(type, receiverType) {
      ZC_IF_SOME(memberField, field) {
        return ParameterFieldShape{param, type, memberField.definition, memberField.type};
      }
    }
  }
  ZC_UNREACHABLE
}

/// \brief The impl head that owns a method definition supplied by a standalone
/// `impl` block, or none when the definition has no implementation owner.
zc::Maybe<identity::ImplId> enclosingImplementation(const BodyCheckingInput& input,
                                                    identity::DefId method) {
  ZC_IF_SOME(entry, input.boundModule.definitions().definition(method)) {
    for (const auto& owner : entry.record().owners()) {
      if (owner.kind() != identity::EnclosingStableOwnerKind::Implementation) { continue; }
      ZC_IF_SOME(key, owner.implKey()) {
        ZC_IF_SOME(impl, input.identities.implementation(key)) { return impl.handle(); }
      }
    }
  }
  return zc::none;
}

/// \brief Resolves the implicit receiver of the method enclosing a `this`
/// expression. Both a shared const receiver and a mutating mutable receiver are
/// accepted; the caller applies the slice-specific mode gate.
///
/// An inherent method names its owner through the member-signature scope. An
/// impl method's signature is module-scoped because its enclosing owner is an
/// impl rather than a definition, so its owner nominal is read from the self
/// type recorded on the verified impl head.
zc::Maybe<EnclosingMethodReceiver> enclosingMethodReceiver(const BodyCheckingInput& input,
                                                           ast::NodeId object) {
  const auto& tree = input.boundModule.tree();
  zc::Maybe<identity::CallableParameterId> receiverParameter;
  for (const auto& binding : input.boundModule.bindings().thisBindings()) {
    if (binding.expression != object) continue;
    if (receiverParameter != zc::none) { return zc::none; }
    receiverParameter = binding.binding.receiverParameter;
  }
  if (receiverParameter == zc::none) { return zc::none; }

  // The implicit receiver is declared with `Self` and is not part of the
  // callable parameter list. Resolve the enclosing method and its receiver from
  // the member-signature scope: the receiver key must name this parameter and
  // the referent is the scope's owner nominal.
  const auto& spans = input.boundModule.parsedModule();
  zc::Maybe<identity::SourceSpan> nodeSpan = spans.spanFor(tree.node(object).range);
  if (nodeSpan == zc::none) { return zc::none; }
  zc::Maybe<identity::DefId> methodDefinition;
  for (const auto& definition : input.boundModule.bindings().definitions()) {
    if (definition.kind != identity::DefinitionKind::Method ||
        !definition.site.value().is<binder::DeclarationDefinitionSite>()) {
      continue;
    }
    const ast::NodeId bodyNode =
        definition.site.value().get<binder::DeclarationDefinitionSite>().node;
    if (!tree.contains(bodyNode)) { continue; }
    auto bodySpan = spans.spanFor(tree.node(bodyNode).range);
    if (bodySpan == zc::none || nodeSpan == zc::none) { continue; }
    if (ZC_ASSERT_NONNULL(bodySpan).byteStart() <= ZC_ASSERT_NONNULL(nodeSpan).byteStart() &&
        ZC_ASSERT_NONNULL(nodeSpan).byteEnd() <= ZC_ASSERT_NONNULL(bodySpan).byteEnd()) {
      if (methodDefinition != zc::none) { return zc::none; }
      methodDefinition = definition.identity;
    }
  }
  if (methodDefinition == zc::none) { return zc::none; }

  auto receiverAuthority = input.identities.callableParameter(ZC_ASSERT_NONNULL(receiverParameter));
  if (receiverAuthority == zc::none) { return zc::none; }
  // The owner nominal of the enclosing method. An inherent method names it in
  // its member-signature scope; an impl method is module-scoped, so its owner is
  // the nominal self type recorded on the verified impl head.
  zc::Maybe<identity::DefId> ownerDefinition;
  zc::Maybe<identity::SemanticTypeId> ownerType;
  ZC_IF_SOME(impl, enclosingImplementation(input, ZC_ASSERT_NONNULL(methodDefinition))) {
    bool foundHead = false;
    for (const auto& head : input.coherence.implHeads()) {
      if (head.impl != impl) { continue; }
      foundHead = true;
      auto selfLookup = input.semanticTypes.get(head.selfType);
      if (!selfLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
      const auto& selfData = selfLookup.get<type::SemanticTypeLookup>().data();
      // A primitive self type (`impl I for str`) has no nominal field carrier
      // for a `this.<field>` projection, so it keeps its capability drain.
      if (!selfData.is<type::semantic::NominalTypeData>()) { return zc::none; }
      if (!selfData.get<type::semantic::NominalTypeData>().arguments.empty()) { return zc::none; }
      ownerType = head.selfType;
      ownerDefinition = selfData.get<type::semantic::NominalTypeData>().definition;
    }
    if (!foundHead) { return zc::none; }
  }
  zc::Maybe<identity::SemanticTypeId> receiverReferenceType;
  zc::Maybe<identity::SemanticTypeId> receiverType;
  bool receiverMutable = false;
  bool moveReceiver = false;
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition != ZC_ASSERT_NONNULL(methodDefinition)) { continue; }
    if (!signature.payload.variant().is<signature::CallableSignature>()) { continue; }
    const auto& callable = signature.payload.variant().get<signature::CallableSignature>();
    if (callable.receiver == zc::none || receiverType != zc::none) { return zc::none; }
    const auto& receiverSignature = ZC_ASSERT_NONNULL(callable.receiver);
    if ((receiverSignature.mode != signature::ReceiverMode::Shared &&
         receiverSignature.mode != signature::ReceiverMode::Mutable &&
         receiverSignature.mode != signature::ReceiverMode::Move) ||
        receiverSignature.parameter != ZC_ASSERT_NONNULL(receiverAuthority).key()) {
      return zc::none;
    }
    moveReceiver = receiverSignature.mode == signature::ReceiverMode::Move;
    receiverMutable = receiverSignature.mode == signature::ReceiverMode::Mutable;
    if (ownerType == zc::none) {
      if (!signature.scope.variant().is<signature::MemberSignatureScope>()) { return zc::none; }
      const auto& scope = signature.scope.variant().get<signature::MemberSignatureScope>();
      // The implicit receiver carries the owner's parametric self type: open
      // type variables for a generic nominal, the zero-argument nominal for a
      // closed one. Building the empty-args nominal here would break the
      // field-shape arity check for a generic owner.
      auto selfType = parametricSelfType(input, scope.owner);
      if (selfType == zc::none) { return zc::none; }
      ownerType = ZC_ASSERT_NONNULL(selfType);
      ownerDefinition = scope.owner;
    }
    if (moveReceiver) {
      // A Move receiver is consumed by value, so the implicit `this` carries
      // the owner nominal type itself rather than a reference wrapping it.
      receiverReferenceType = ownerType;
    } else {
      auto referenceAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
          type::semantic::ReferenceTypeData{receiverMutable ? type::semantic::Mutability::Mutable
                                                            : type::semantic::Mutability::Const,
                                            ZC_ASSERT_NONNULL(ownerType)}));
      if (!referenceAdmitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
      auto referenceInterned = input.semanticTypes.intern(
          zc::mv(referenceAdmitted).get<type::semantic::CanonicalTypeData>());
      if (!referenceInterned.is<type::SemanticTypeInterned>()) { return zc::none; }
      receiverReferenceType = referenceInterned.get<type::SemanticTypeInterned>().id;
    }
    receiverType = ownerType;
  }
  if (receiverType == zc::none || receiverReferenceType == zc::none ||
      ownerDefinition == zc::none) {
    return zc::none;
  }
  auto referenceLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverReferenceType));
  if (!referenceLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& referenceData = referenceLookup.get<type::SemanticTypeLookup>().data();
  if (moveReceiver) {
    if (!referenceData.is<type::semantic::NominalTypeData>()) { return zc::none; }
  } else if (!referenceData.is<type::semantic::ReferenceTypeData>() ||
             (referenceData.get<type::semantic::ReferenceTypeData>().mutability ==
              type::semantic::Mutability::Mutable) != receiverMutable) {
    return zc::none;
  }
  return EnclosingMethodReceiver{
      ZC_ASSERT_NONNULL(receiverParameter),     ZC_ASSERT_NONNULL(methodDefinition),
      ZC_ASSERT_NONNULL(ownerDefinition),       ZC_ASSERT_NONNULL(receiverType),
      ZC_ASSERT_NONNULL(receiverReferenceType), receiverMutable};
}

/// \brief Resolves `this.field` inside an inherent method body to the
/// receiver parameter and field definition. Both a shared const receiver and a
/// mutating mutable receiver are accepted; the receiver source type is read from
/// the typed `this` expression and its mutability is returned to the caller.
zc::Maybe<ThisReceiverFieldShape> thisReceiverFieldShape(const BodyCheckingInput& input,
                                                         ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  auto receiver = enclosingMethodReceiver(input, object);
  if (receiver == zc::none) { return zc::none; }

  // Resolve the field against the receiver's instantiated self type: an open
  // parametric nominal for a generic owner, the zero-argument nominal for a
  // closed one. Looking it up from the resolved receiver keeps the field
  // substitution arity aligned with the owner's declared generic parameters;
  // passing an empty-args nominal would trip the substitution arity gate for a
  // generic owner.
  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiver).receiverType);
  if (!receiverLookup.is<type::SemanticTypeLookup>()) { return zc::none; }
  const auto& receiverData = receiverLookup.get<type::SemanticTypeLookup>().data();
  if (!receiverData.is<type::semantic::NominalTypeData>()) { return zc::none; }
  auto field = nominalFieldShape(
      input, receiverData.get<type::semantic::NominalTypeData>(),
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) { return zc::none; }
  return ThisReceiverFieldShape{ZC_ASSERT_NONNULL(receiver).receiverParameter,
                                ZC_ASSERT_NONNULL(receiver).receiverType,
                                ZC_ASSERT_NONNULL(receiver).receiverReferenceType,
                                ZC_ASSERT_NONNULL(field).definition,
                                ZC_ASSERT_NONNULL(field).type,
                                ZC_ASSERT_NONNULL(receiver).receiverMutable};
}

/// \brief Resolves the owner nominal definition of the destructor enclosing a
/// `this` expression. The destructor's signature scope is
/// ModuleDefinitionSignatureScope (the binder classifies it as a module-scope
/// callable), so the owner nominal cannot be read from the signature scope.
/// Walk the destructor's stable owners to find the enclosing nominal.
zc::Maybe<identity::DefId> destructorOwnerDefinition(const BodyCheckingInput& input,
                                                     ast::NodeId object) {
  auto owner = enclosingBodyOwner(input.boundModule, object);
  if (owner == zc::none) { return zc::none; }
  zc::Maybe<identity::DefId> ownerDefinition;
  for (const auto& definition : input.boundModule.definitions().definitions()) {
    if (definition.definition != ZC_ASSERT_NONNULL(owner)) { continue; }
    const auto owners = definition.record.owners();
    for (size_t remaining = owners.size(); remaining > 0; --remaining) {
      const auto& stableOwner = owners[remaining - 1];
      if (stableOwner.kind() != identity::EnclosingStableOwnerKind::Definition) { continue; }
      auto ownerKey = stableOwner.definitionKey();
      ZC_IF_SOME(key, ownerKey) {
        for (const auto& candidate : input.boundModule.definitions().definitions()) {
          if (candidate.key == key) {
            ownerDefinition = candidate.definition;
            break;
          }
        }
      }
      break;
    }
    break;
  }
  return ownerDefinition;
}

/// \brief Resolves `this.field` inside a destructor body to the owner nominal
/// and field definition. The destruction place is always mutable.
zc::Maybe<DestructorFieldShape> destructorFieldShape(const BodyCheckingInput& input,
                                                     ast::NodeId node) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression) {
    return zc::none;
  }
  const auto& member = tree.node(node);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(object) || tree.node(object).kind != ast::SyntaxKind::ThisExpr) {
    return zc::none;
  }
  auto ownerDefinition = destructorOwnerDefinition(input, object);
  if (ownerDefinition == zc::none) { return zc::none; }
  auto field = nominalFieldShape(
      input, closedNominalData(ZC_ASSERT_NONNULL(ownerDefinition)),
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord])));
  if (field == zc::none) { return zc::none; }
  auto admitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::NominalTypeData{ZC_ASSERT_NONNULL(ownerDefinition), {}}));
  if (!admitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto interned =
      input.semanticTypes.intern(zc::mv(admitted).get<type::semantic::CanonicalTypeData>());
  if (!interned.is<type::SemanticTypeInterned>()) { return zc::none; }
  const auto ownerType = interned.get<type::SemanticTypeInterned>().id;
  auto referenceAdmitted = input.semanticTypes.canonicalizeClosed(type::semantic::TypeData(
      type::semantic::ReferenceTypeData{type::semantic::Mutability::Mutable, ownerType}));
  if (!referenceAdmitted.is<type::semantic::CanonicalTypeData>()) { return zc::none; }
  auto referenceInterned = input.semanticTypes.intern(
      zc::mv(referenceAdmitted).get<type::semantic::CanonicalTypeData>());
  if (!referenceInterned.is<type::SemanticTypeInterned>()) { return zc::none; }
  const auto ownerReferenceType = referenceInterned.get<type::SemanticTypeInterned>().id;
  return DestructorFieldShape{ZC_ASSERT_NONNULL(ownerDefinition), ownerType, ownerReferenceType,
                              ZC_ASSERT_NONNULL(field).definition, ZC_ASSERT_NONNULL(field).type};
}

bool isStaticLengthMember(const CheckerBoundModuleView& boundModule, ast::NodeId node) {
  const auto& tree = boundModule.tree();
  if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::MemberExpression ||
      isMethodCallCallee(tree, node)) {
    return false;
  }
  const auto& member = tree.node(node);
  const auto access =
      static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]);
  const ast::IdentId property(member.payload.words[ast::kMemberExpressionPropertyWord]);
  if (access != ast::MemberAccessKind::Dot || tree.ident(property) != "length"_zc) return false;
  const ast::NodeId object(member.payload.words[ast::kMemberExpressionObjectWord]);
  const auto local = resolvedOwnerLocal(boundModule.bindings(), object);
  if (local == zc::none) return false;
  const auto initializer = ownerLocalInitializer(boundModule, ZC_ASSERT_NONNULL(local));
  if (initializer == zc::none || !tree.contains(ZC_ASSERT_NONNULL(initializer))) return false;
  const auto value = ZC_ASSERT_NONNULL(initializer);
  const auto kind = tree.node(value).kind;
  if (kind != ast::SyntaxKind::ArrayLiteral && kind != ast::SyntaxKind::StringLiteralExpr) {
    return false;
  }
  const auto binding = tree.parentOf(tree.parentOf(tree.parentOf(value)));
  if (!tree.contains(binding) || tree.node(binding).kind != ast::SyntaxKind::LetStmt) return false;
  return static_cast<ast::BindingDeclarationKind>(
             tree.node(binding).payload.words[ast::kLetStmtKindWord]) ==
         ast::BindingDeclarationKind::Let;
}

/// \brief Returns the resolved method when a well-formed shared-receiver
/// inherent method call on an immutable owner local cannot be lowered yet.
///
/// This mirrors concreteMethodCallShape's gates exactly, with the two receiver
/// choices inverted: the receiver is an immutable (`let`) owner local rather
/// than a `mut` one, and the resolved method's receiver mode is Shared rather
/// than Mutable. The later HIR/MIR/LIR phases do not admit this shape, so it
/// must reach a capability rejection (ZOM4125) instead of an invariant. Returns
/// none for every shape the mutable rail accepts or for malformed input, so
/// those keep their existing diagnostics.
zc::Maybe<identity::DeclaredDefinitionName> unsupportedSharedReceiverInherentMethodCall(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  const ast::NodeList arguments{call.payload.words[ast::kCallExpressionArgsFirstWord],
                                call.payload.words[ast::kCallExpressionArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty() || !tree.contains(arguments)) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr ||
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) == zc::none ||
      isMutableOwnerLocal(input.boundModule, receiverNode)) {
    return zc::none;
  }
  const auto receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  if (receiverSourceType == zc::none) { return zc::none; }
  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverSourceType));
  if (!receiverLookup.is<type::SemanticTypeLookup>() ||
      !receiverLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::NominalTypeData>()) {
    return zc::none;
  }
  const auto& nominal =
      receiverLookup.get<type::SemanticTypeLookup>().data().get<type::semantic::NominalTypeData>();
  if (nominal.arguments.size() != 0) return zc::none;

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::DeclaredDefinitionName> selectedName;
  uint32_t parameterCount = 0;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != nominal.definition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (namedMethod) {
        for (const auto& binding : input.boundModule.bindings().definitions()) {
          if (binding.identity == candidate) { selectedName = binding.name.clone(); }
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != nominal.definition || callable.genericParameters.size() != 0 ||
            callable.receiver == zc::none || callable.raises != zc::none ||
            callable.abi != zc::none) {
          return zc::none;
        }
        ZC_IF_SOME(receiver, callable.receiver) {
          if (receiver.mode != signature::ReceiverMode::Shared) return zc::none;
        }
        for (const auto& parameter : callable.parameters) {
          if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
            return zc::none;
          }
          ++parameterCount;
        }
        selected = candidate;
      }
    }
  }
  if (selected == zc::none || parameterCount != arguments.size) { return zc::none; }
  bool deferredMember = false;
  for (const auto& fact : input.boundModule.bindings().deferredMembers()) {
    if (fact.node != callee || fact.base != receiverNode || fact.member.text() != memberName ||
        fact.expectedNamespaces.size() != 1 ||
        fact.expectedNamespaces[0] != binder::Namespace::Value ||
        fact.genericArguments.size() != 0 || deferredMember) {
      continue;
    }
    deferredMember = true;
  }
  if (!deferredMember) return zc::none;
  return selectedName;
}

zc::Maybe<ReceiverMethodCallName> receiverMethodCallName(
    const BodyCheckingInput& input, zc::ArrayPtr<const checked::NodeTypeMap::Entry> nodeTypes,
    ast::NodeId callNode) {
  const auto& tree = input.boundModule.tree();
  if (!tree.contains(callNode) || tree.node(callNode).kind != ast::SyntaxKind::CallExpression) {
    return zc::none;
  }
  const auto& call = tree.node(callNode);
  const ast::NodeId callee(call.payload.words[ast::kCallExpressionCalleeWord]);
  const ast::NodeList typeArguments{call.payload.words[ast::kCallExpressionTypeArgsFirstWord],
                                    call.payload.words[ast::kCallExpressionTypeArgsSizeWord]};
  if (!tree.contains(callee) || tree.node(callee).kind != ast::SyntaxKind::MemberExpression ||
      !tree.contains(typeArguments) || !typeArguments.empty()) {
    return zc::none;
  }
  const auto& member = tree.node(callee);
  if (static_cast<ast::MemberAccessKind>(member.payload.words[ast::kMemberExpressionAccessWord]) !=
      ast::MemberAccessKind::Dot) {
    return zc::none;
  }
  const ast::NodeId receiverNode(member.payload.words[ast::kMemberExpressionObjectWord]);
  if (!tree.contains(receiverNode) || tree.node(receiverNode).kind != ast::SyntaxKind::IdentExpr) {
    return zc::none;
  }
  const bool ownerLocalReceiver =
      resolvedOwnerLocal(input.boundModule.bindings(), receiverNode) != zc::none;
  const bool parameterReceiver =
      !ownerLocalReceiver &&
      resolvedCallableParameter(input.boundModule.bindings(), receiverNode) != zc::none;
  if (!ownerLocalReceiver && !parameterReceiver) { return zc::none; }
  zc::Maybe<identity::SemanticTypeId> receiverSourceType;
  if (ownerLocalReceiver) {
    receiverSourceType = ownerLocalReferenceType(input, receiverNode, nodeTypes);
  } else {
    receiverSourceType = callableParameterReferenceType(input, receiverNode);
  }
  if (receiverSourceType == zc::none) return zc::none;

  const auto memberName =
      tree.ident(ast::IdentId(member.payload.words[ast::kMemberExpressionPropertyWord]));
  auto sourceName = identity::DeclaredDefinitionName::fromSource(memberName);
  if (sourceName == zc::none) return zc::none;

  auto receiverLookup = input.semanticTypes.get(ZC_ASSERT_NONNULL(receiverSourceType));
  if (!receiverLookup.is<type::SemanticTypeLookup>() ||
      !receiverLookup.get<type::SemanticTypeLookup>()
           .data()
           .is<type::semantic::NominalTypeData>()) {
    // A receiver whose type is not a closed nominal (a primitive such as str,
    // a `dyn` interface, ...) still names a dot-method call that has no
    // lowering yet, whether the receiver is an owner local or a by-value
    // parameter; drain it with the source spelling instead of an invariant.
    return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(sourceName)), false, 0};
  }
  const auto& nominal =
      receiverLookup.get<type::SemanticTypeLookup>().data().get<type::semantic::NominalTypeData>();
  if (nominal.arguments.size() != 0) return zc::none;

  zc::Maybe<identity::DefId> selected;
  zc::Maybe<identity::DeclaredDefinitionName> selectedName;
  uint32_t parameterCount = 0;
  for (const auto& nominalSignature : input.signatureFacts.signatures()) {
    if (nominalSignature.definition != nominal.definition ||
        !nominalSignature.payload.variant().is<signature::NominalSignature>()) {
      continue;
    }
    const auto& nominalFacts =
        nominalSignature.payload.variant().get<signature::NominalSignature>();
    if (nominalFacts.genericParameters.size() != 0) return zc::none;
    for (const auto candidate : nominalFacts.members) {
      bool namedMethod = false;
      for (const auto& definition : input.boundModule.definitions().definitions()) {
        if (definition.definition == candidate &&
            definition.record.kind() == identity::DefinitionKind::Method &&
            definition.record.name() == memberName) {
          namedMethod = true;
        }
      }
      if (namedMethod) {
        for (const auto& binding : input.boundModule.bindings().definitions()) {
          if (binding.identity == candidate) { selectedName = binding.name.clone(); }
        }
      }
      if (!namedMethod) continue;
      if (selected != zc::none) return zc::none;
      for (const auto& methodSignature : input.signatureFacts.signatures()) {
        if (methodSignature.definition != candidate ||
            !methodSignature.scope.variant().is<signature::MemberSignatureScope>() ||
            !methodSignature.payload.variant().is<signature::CallableSignature>()) {
          continue;
        }
        const auto& scope = methodSignature.scope.variant().get<signature::MemberSignatureScope>();
        const auto& callable =
            methodSignature.payload.variant().get<signature::CallableSignature>();
        if (scope.owner != nominal.definition || callable.genericParameters.size() != 0 ||
            callable.receiver == zc::none || callable.raises != zc::none ||
            callable.abi != zc::none) {
          return zc::none;
        }
        for (const auto& parameter : callable.parameters) {
          if (parameter.hasDefault || parameter.mode != signature::ParameterMode::Value) {
            return zc::none;
          }
          ++parameterCount;
        }
        selected = candidate;
      }
    }
  }
  if (selected == zc::none) {
    // The method may be supplied by `impl I for T` rather than by the nominal's
    // own members. Report its declared parameter count so a genuine argument
    // mismatch stays ZOM4036 instead of collapsing into the capability drain.
    // A name declared by more than one impl is ambiguous and keeps the drain.
    auto selfCanonical = input.semanticTypes.canonicalizeClosed(
        type::semantic::TypeData(type::semantic::NominalTypeData{nominal.definition, {}}));
    if (selfCanonical.is<type::semantic::CanonicalTypeData>()) {
      auto selfInterned = input.semanticTypes.intern(
          zc::mv(selfCanonical).get<type::semantic::CanonicalTypeData>());
      if (selfInterned.is<type::SemanticTypeInterned>()) {
        const auto selfType = selfInterned.get<type::SemanticTypeInterned>().id;
        zc::Maybe<identity::ImplId> declaringImpl;
        bool ambiguousImpl = false;
        for (const auto& head : input.coherence.implHeads()) {
          if (head.selfType != selfType || head.genericParameters.size() != 0) { continue; }
          if (!implDeclaresMethod(input, head.impl, memberName)) { continue; }
          if (declaringImpl != zc::none) {
            ambiguousImpl = true;
            break;
          }
          declaringImpl = head.impl;
        }
        if (!ambiguousImpl && declaringImpl != zc::none) {
          auto declaringEntry = input.identities.implementation(ZC_ASSERT_NONNULL(declaringImpl));
          if (declaringEntry != zc::none) {
            const auto& declaringKey = ZC_ASSERT_NONNULL(declaringEntry).key();
            zc::Maybe<identity::DefId> implMethod;
            for (const auto& definition : input.boundModule.definitions().definitions()) {
              if (definition.record.kind() != identity::DefinitionKind::Method ||
                  definition.record.name() != memberName) {
                continue;
              }
              for (const auto& owner : definition.record.owners()) {
                if (owner.kind() != identity::EnclosingStableOwnerKind::Implementation) {
                  continue;
                }
                ZC_IF_SOME(ownerImpl, owner.implKey()) {
                  if (ownerImpl == declaringKey) { implMethod = definition.definition; }
                }
              }
            }
            ZC_IF_SOME(method, implMethod) {
              for (const auto& semanticSignature : input.signatureFacts.signatures()) {
                if (semanticSignature.definition != method ||
                    !semanticSignature.payload.variant().is<signature::CallableSignature>()) {
                  continue;
                }
                const auto& callable =
                    semanticSignature.payload.variant().get<signature::CallableSignature>();
                return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(sourceName)), true,
                                              static_cast<uint32_t>(callable.parameters.size())};
              }
            }
          }
        }
      }
    }
    return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(sourceName)), false, 0};
  }
  if (selectedName == zc::none) return zc::none;
  return ReceiverMethodCallName{zc::mv(ZC_ASSERT_NONNULL(selectedName)), true, parameterCount};
}

}  // namespace zomlang::compiler::checker::body::detail
