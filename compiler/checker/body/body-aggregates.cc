// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include <cstdint>

#include "compiler/ast/generated/node-payload.h"
#include "compiler/ast/generated/node-traverse.h"
#include "compiler/basic/sort.h"
#include "compiler/binder/metadata/definition-inventory.h"
#include "compiler/checker/body/body-checker-context.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/nominal-substitution.h"
#include "compiler/checker/facts/scalar-literal-facts.h"
#include "compiler/checker/inference/inference-recovery-context.h"
#include "compiler/checker/operator-kind.h"
#include "compiler/type/semantic-type-data.h"
#include "compiler/type/type-substitution.h"

namespace zomlang::compiler::checker::body::detail {

CheckOutcome BodyCheckingContext::checkReadIndex(const BodyProductionSite& site,
                                                 TypeHint& producedType) {
  auto shape = readIndexShape(input, site.node, nodeTypes.asPtr());
  if (shape == zc::none) return rejectUnsupported(site);
  auto& value = ZC_ASSERT_NONNULL(shape);
  if (isUpdateOperand(syntaxTree, site.node)) {
    const auto collection = lookupTypeData(input, value.collectionType);
    if (collection == zc::none ||
        !ZC_ASSERT_NONNULL(collection).is<type::semantic::FixedArrayTypeData>() ||
        !isMutableOwnerLocal(input.boundModule, value.baseNode)) {
      return rejectUnsupported(site);
    }
    value.writing = true;
  }
  const bool borrowed = isBorrowOperand(syntaxTree, site.node);
  if (borrowed) {
    auto collection = lookupTypeData(input, value.collectionType);
    if (collection == zc::none ||
        !ZC_ASSERT_NONNULL(collection).is<type::semantic::FixedArrayTypeData>()) {
      return rejectUnsupported(site);
    }
  }
  const bool readsElement = !value.writing && !borrowed;
  auto evidence = readsElement ? copyEvidence(input, value.elementType) : zc::none;
  if (readsElement && evidence == zc::none) return rejectUnsupported(site);
  auto receiverType = value.collectionType;
  auto accessResult = value.elementType;
  if (value.writing) {
    const auto receiverReference =
        internTypeData(input, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                  type::semantic::Mutability::Mutable, value.collectionType}));
    const auto elementReference =
        internTypeData(input, type::semantic::TypeData(type::semantic::ReferenceTypeData{
                                  type::semantic::Mutability::Mutable, value.elementType}));
    if (receiverReference == zc::none || elementReference == zc::none) {
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::InvalidFact, module, site.key.schemaPreorder, zc::none,
          site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Index)));
    }
    receiverType = ZC_ASSERT_NONNULL(receiverReference);
    accessResult = ZC_ASSERT_NONNULL(elementReference);
  }
  producedType = value.elementType;
  zc::Maybe<checked::CoercionAdjustment> noBaseAdjustment;
  zc::Maybe<checked::CheckedArgumentFact> receiver;
  receiver = checked::CheckedArgumentFact{value.baseNode, value.collectionType, receiverType,
                                          zc::mv(noBaseAdjustment)};
  zc::Maybe<signature::ReceiverMode> receiverMode =
      value.writing ? signature::ReceiverMode::Mutable : signature::ReceiverMode::Shared;
  zc::Vector<checked::ReceiverAdjustmentStep> adjustmentSteps;
  adjustmentSteps.add(value.writing ? checked::ReceiverAdjustmentStep::BorrowMutable
                                    : checked::ReceiverAdjustmentStep::BorrowShared);
  zc::Maybe<checked::ReceiverAdjustment> receiverAdjustment;
  receiverAdjustment = checked::ReceiverAdjustment{
      value.collectionType, receiverType, zc::mv(adjustmentSteps), site.key.sourceSpan.clone()};
  zc::Vector<checked::CheckedArgumentFact> arguments;
  zc::Maybe<checked::CoercionAdjustment> noIndexAdjustment;
  arguments.add(checked::CheckedArgumentFact{value.indexNode, value.indexType, value.indexType,
                                             zc::mv(noIndexAdjustment)});
  zc::Maybe<checked::CanonicalSubstitutionId> noSubstitutions;
  zc::Maybe<checked::WitnessArgumentsId> noWitnesses;
  zc::Maybe<identity::SemanticTypeId> noRaises;
  calls.add(checked::CallFactMap::Entry{
      site.node,
      checked::TypedCallFact{
          site.node,
          checked::CheckedCallEnvelope{
              checked::SelectedCallable(checked::PrimitiveCallable{
                  value.writing ? PrimitiveOperation::IndexMut : PrimitiveOperation::Index}),
              value.collectionType, zc::mv(receiver), zc::mv(receiverMode),
              zc::mv(receiverAdjustment), zc::mv(arguments), accessResult, accessResult,
              zc::mv(noSubstitutions), zc::mv(noWitnesses), zc::mv(noRaises)},
          site.key.sourceSpan.clone()},
      zc::Array<uint8_t>()});
  zc::Vector<checked::PlaceProjection> projections;
  projections.add(checked::PlaceProjection(checked::IndexProjection{value.indexNode}));
  const bool writable =
      value.writing || (borrowed && isMutableOwnerLocal(input.boundModule, value.baseNode));
  places.add(checked::PlaceFactMap::Entry{
      site.node,
      checked::CheckedPlaceFact{site.node, zc::mv(value.root), zc::mv(projections),
                                value.elementType, writable, false},
      zc::Array<uint8_t>()});
  indexes.add(checked::IndexFactMap::Entry{
      site.node,
      checked::CheckedIndexFact{
          site.node, value.collectionType, value.indexType, value.elementType,
          value.writing ? checked::IndexAccessMode::MutablePlace : checked::IndexAccessMode::Read,
          accessResult},
      zc::Array<uint8_t>()});
  ZC_IF_SOME(copy, evidence) {
    markerObligations.add(checked::MarkerObligationFactMap::Entry{
        site.node,
        checked::MarkerObligationFact{
            site.node, value.elementType,
            input.standardMarkers.definition(source::core::CoreSemanticRole::Copy),
            checked::Polarity::Positive, zc::mv(copy)},
        zc::Array<uint8_t>()});
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkOwnerLocalFieldReference(const BodyProductionSite& site,
                                                                TypeHint& producedType) {
  auto thisShape = thisReceiverFieldShape(input, site.node);
  auto destructorShape = thisShape != zc::none ? zc::Maybe<DestructorFieldShape>{zc::none}
                                               : destructorFieldShape(input, site.node);
  auto shape = (thisShape != zc::none || destructorShape != zc::none)
                   ? zc::none
                   : ownerLocalFieldShape(input, site.node, nodeTypes.asPtr());
  auto parameterShape = (thisShape != zc::none || destructorShape != zc::none || shape != zc::none)
                            ? zc::none
                            : parameterFieldShape(input, site.node, nodeTypes.asPtr());
  if (thisShape == zc::none && destructorShape == zc::none && shape == zc::none &&
      parameterShape == zc::none) {
    return checkDereferencedField(site, producedType);
  }
  ZC_IF_SOME(value, thisShape) {
    producedType = value.fieldType;
    zc::Maybe<checked::CoercionAdjustment> noAdjustment;
    members.add(checked::MemberFactMap::Entry{
        site.node,
        checked::CheckedMemberFact{site.node, value.receiverType, value.field, value.fieldType,
                                   zc::mv(noAdjustment)},
        zc::Array<uint8_t>()});
    zc::Vector<checked::PlaceProjection> projections;
    projections.add(checked::PlaceProjection(checked::FieldProjection{value.field}));
    // A place reached through a mutable receiver is itself mutable; the
    // receiver field-write arm requires that bit on its target.
    places.add(checked::PlaceFactMap::Entry{
        site.node,
        checked::CheckedPlaceFact{
            site.node,
            checked::PlaceRoot(checked::CallableParameterPlaceRoot{value.receiverParameter}),
            zc::mv(projections), value.fieldType, value.receiverMutable, true},
        zc::Array<uint8_t>()});
  }
  ZC_IF_SOME(value, destructorShape) {
    producedType = value.fieldType;
    zc::Maybe<checked::CoercionAdjustment> noAdjustment;
    members.add(checked::MemberFactMap::Entry{
        site.node,
        checked::CheckedMemberFact{site.node, value.receiverType, value.field, value.fieldType,
                                   zc::mv(noAdjustment)},
        zc::Array<uint8_t>()});
    zc::Vector<checked::PlaceProjection> projections;
    projections.add(checked::PlaceProjection(checked::FieldProjection{value.field}));
    // The destruction place is represented as a temporary root keyed by
    // the `this` expression node. The HIR builder dead-folds the store
    // when the destructor is never called, so the root is only used for
    // checker-internal place validation.
    const ast::NodeId object(
        input.boundModule.tree().node(site.node).payload.words[ast::kMemberExpressionObjectWord]);
    places.add(checked::PlaceFactMap::Entry{
        site.node,
        checked::CheckedPlaceFact{site.node,
                                  checked::PlaceRoot(checked::TemporaryPlaceRoot{object}),
                                  zc::mv(projections), value.fieldType, true, true},
        zc::Array<uint8_t>()});
  }
  ZC_IF_SOME(value, shape) {
    producedType = value.fieldType;
    zc::Maybe<checked::CoercionAdjustment> noAdjustment;
    members.add(checked::MemberFactMap::Entry{
        site.node,
        checked::CheckedMemberFact{site.node, value.receiverType, value.field, value.fieldType,
                                   zc::mv(noAdjustment)},
        zc::Array<uint8_t>()});
    zc::Vector<checked::PlaceProjection> projections;
    projections.add(checked::PlaceProjection(checked::FieldProjection{value.field}));
    places.add(checked::PlaceFactMap::Entry{
        site.node,
        checked::CheckedPlaceFact{site.node,
                                  checked::PlaceRoot(checked::OwnerLocalPlaceRoot{value.binding}),
                                  zc::mv(projections), value.fieldType, value.mutablePlace, true},
        zc::Array<uint8_t>()});
  }
  ZC_IF_SOME(value, parameterShape) {
    producedType = value.fieldType;
    zc::Maybe<checked::CoercionAdjustment> noAdjustment;
    members.add(checked::MemberFactMap::Entry{
        site.node,
        checked::CheckedMemberFact{site.node, value.receiverType, value.field, value.fieldType,
                                   zc::mv(noAdjustment)},
        zc::Array<uint8_t>()});
    zc::Vector<checked::PlaceProjection> projections;
    projections.add(checked::PlaceProjection(checked::FieldProjection{value.field}));
    places.add(checked::PlaceFactMap::Entry{
        site.node,
        checked::CheckedPlaceFact{
            site.node, checked::PlaceRoot(checked::CallableParameterPlaceRoot{value.parameter}),
            zc::mv(projections), value.fieldType, false, true},
        zc::Array<uint8_t>()});
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkStructLiteral(const BodyProductionSite& site,
                                                     TypeHint& producedType) {
  auto built = buildStructLiteral(input, site.node, nodeTypes.asPtr());
  // Resolve extended field erasures without changing the field-shape
  // builder's local dispatch slice or the published types of the operands.
  const size_t firstFieldErase = dynErases.size();
  if (built != zc::none && ZC_ASSERT_NONNULL(built).is<StructLiteralRejection>() &&
      ZC_ASSERT_NONNULL(built).get<StructLiteralRejection>().kind ==
          StructLiteralRejection::Kind::TypeMismatch) {
    const auto& literal = syntaxTree.node(site.node);
    const ast::NodeList properties{
        literal.payload.words[ast::kStructLiteralExprPropertiesFirstWord],
        literal.payload.words[ast::kStructLiteralExprPropertiesSizeWord]};
    zc::Vector<checked::NodeTypeMap::Entry> fieldTypes(properties.size);
    zc::Maybe<CheckOutcome> rejectedErasure;
    TypeHint rejectedSource;
    TypeHint rejectedTarget;
    for (const auto property : syntaxTree.list(properties)) {
      if (syntaxTree.node(property).kind != ast::SyntaxKind::ObjectProperty) continue;
      const ast::NodeId source(
          syntaxTree.node(property).payload.words[ast::kObjectPropertyValueWord]);
      ZC_IF_SOME(type, typeOf(source)) {
        auto fieldType = type;
        if (rejectedErasure == zc::none) {
          ZC_IF_SOME(target, expectedChild(source)) {
            ZC_IF_SOME(erasure, checkDynErase(site, source, type, target,
                                              checked::CoercionSite::AggregateField,
                                              /*diagnoseMissingImpl=*/false)) {
              if (erasure.matched()) {
                fieldType = target;
              } else {
                rejectedSource = type;
                rejectedTarget = target;
                rejectedErasure = zc::mv(erasure);
              }
            }
          }
        }
        fieldTypes.add(checked::NodeTypeMap::Entry{source, fieldType, {}});
      }
    }
    if (dynErases.size() != firstFieldErase || rejectedErasure != zc::none) {
      built = buildStructLiteral(input, site.node, fieldTypes.asPtr());
      ZC_IF_SOME(rejection, rejectedErasure) {
        ZC_IF_SOME(shape, built) {
          if (shape.is<StructLiteralRejection>()) {
            const auto& failure = shape.get<StructLiteralRejection>();
            if (failure.kind == StructLiteralRejection::Kind::TypeMismatch &&
                failure.actualType == rejectedSource && failure.expectedType == rejectedTarget) {
              return zc::mv(rejection);
            }
          }
        }
      }
    }
  }
  if (built == zc::none) {
    ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
      return zc::mv(drained);
    }
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
        zc::none, site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Aggregate)));
  }
  ZC_IF_SOME(result, built) {
    if (result.is<StructLiteralRejection>()) {
      const auto& rejection = result.get<StructLiteralRejection>();
      // Mirrors the pre-pass drain: a field value whose NodeType fact
      // is produced in a later stage drains as a capability rejection
      // rather than an invariant.
      if (rejection.kind == StructLiteralRejection::Kind::UnsupportedFieldValue) {
        ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
          return zc::mv(drained);
        }
      }
      ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
        ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
          switch (rejection.kind) {
            case StructLiteralRejection::Kind::UnknownField:
            case StructLiteralRejection::Kind::DuplicateField: {
              ZC_IF_SOME(name, rejection.name) {
                zc::Vector<checked::CheckerDisplayArgument> arguments;
                arguments.add(
                    checked::CheckerDisplayArgument(checked::IdentifierDisplayArg{name.clone()}));
                const auto diagnostic = rejection.kind == StructLiteralRejection::Kind::UnknownField
                                            ? checked::CheckerErrorId::UnknownStructField()
                                            : checked::CheckerErrorId::DuplicateStructField();
                return BodyCheckingResult(attachRecoveryLedger(
                    rejectAggregateLiteralField(site, ownerOrdinal, diagnostic, zc::mv(arguments)),
                    input, factStoreBrands));
              }
              break;
            }
            case StructLiteralRejection::Kind::MissingField: {
              ZC_IF_SOME(field, rejection.field) {
                zc::Vector<checked::CheckerDisplayArgument> arguments;
                arguments.add(
                    checked::CheckerDisplayArgument(checked::DefinitionDisplayArg{field}));
                return BodyCheckingResult(attachRecoveryLedger(
                    rejectAggregateLiteralField(site, ownerOrdinal,
                                                checked::CheckerErrorId::MissingStructField(),
                                                zc::mv(arguments)),
                    input, factStoreBrands));
              }
              break;
            }
            case StructLiteralRejection::Kind::UnsupportedIntegerField:
              return BodyCheckingResult(
                  attachRecoveryLedger(rejectUnsupportedFunctionBodyConstruct(site, ownerOrdinal),
                                       input, factStoreBrands));
            case StructLiteralRejection::Kind::UnsupportedFieldValue:
              // Already drained above via drainUnsupportedBodyConstruct;
              // if that returned none the fallthrough invariant stands.
              break;
            case StructLiteralRejection::Kind::TypeMismatch:
              ZC_IF_SOME(expected, rejection.expectedType) {
                ZC_IF_SOME(actual, rejection.actualType) {
                  return BodyCheckingResult(
                      attachRecoveryLedger(rejectTypeMismatch(site, ownerOrdinal, expected, actual),
                                           input, factStoreBrands));
                }
              }
              break;
          }
        }
      }
      return BodyCheckingResult(rejectInvariant(
          signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
          zc::none, site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Aggregate)));
    }
    auto& value = result.get<StructLiteralShape>();
    producedType = value.type;
    // Restore the original type of each extended-erasure operand. The
    // adjustment is attached once the witness store has been frozen.
    for (auto& element : value.elements) {
      element.sourceType = ZC_ASSERT_NONNULL(typeOf(element.sourceNode));
    }
    // Per-field concrete-to-existential erasures participate in witness
    // store construction; their AggregateElementFact.adjustment is
    // patched after the witness store freezes.
    for (auto& fe : value.fieldErasures) {
      zc::Vector<checked::AssociatedTypeBindingData> bindings;
      const auto& target = ZC_ASSERT_NONNULL(existentialType(input.semanticTypes, fe.targetType));
      for (const auto& binding : target.associatedBindings) {
        bindings.add(checked::AssociatedTypeBindingData{binding.associated, binding.type});
      }
      dynErases.add(SelectedDynErase{fe.valueNode,
                                     fe.sourceType,
                                     fe.targetType,
                                     fe.interface,
                                     {},
                                     fe.impl,
                                     zc::mv(bindings),
                                     checked::CoercionSite::AggregateField});
    }
    aggregates.add(checked::AggregateFactMap::Entry{
        site.node,
        checked::CheckedAggregateFact{
            site.node, checked::AggregateKind(checked::NominalAggregate{value.definition}),
            value.type, zc::mv(value.elements), site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
    ZC_IF_SOME(declared, ownerLocalInitializerDeclaredType(input.boundModule, input.identities,
                                                           input.semanticTypes, site.node,
                                                           &input.importedSignatures)) {
      const auto produced = ZC_ASSERT_NONNULL(producedType);
      if (declared != produced) {
        ZC_IF_SOME(erasure, checkDynErase(site, site.node, produced, declared,
                                          checked::CoercionSite::AnnotatedInitializer)) {
          return zc::mv(erasure);
        }
        ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
          ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, owner)) {
            return BodyCheckingResult(attachRecoveryLedger(
                rejectTypeMismatch(site, ordinal, declared, produced), input, factStoreBrands));
          }
        }
      }
    }
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkArrayLiteral(const BodyProductionSite& site,
                                                    TypeHint& producedType) {
  auto result = buildArrayLiteral(input, site.node, nodeTypes.asPtr());
  if (result.is<UnsupportedArrayLiteral>()) return rejectUnsupported(site);
  if (result.is<ArrayLiteralShape>()) {
    auto& value = result.get<ArrayLiteralShape>();
    aggregates.add(checked::AggregateFactMap::Entry{
        site.node,
        checked::CheckedAggregateFact{site.node, checked::AggregateKind(checked::ArrayAggregate{}),
                                      value.type, zc::mv(value.elements),
                                      site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
    producedType = value.type;
    return {};
  }
  ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
    ZC_IF_SOME(ownerOrdinal, definitionPreorder(input.boundModule, owner)) {
      if (result.is<ArrayLiteralElementMismatch>()) {
        const auto& mismatch = result.get<ArrayLiteralElementMismatch>();
        ZC_IF_SOME(elementSite, siteFor(mismatch.element)) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectArrayElementTypeMismatch(elementSite, ownerOrdinal, mismatch), input,
              factStoreBrands));
        }
      } else {
        const auto& mismatch = result.get<ArrayLiteralLengthMismatch>();
        auto actual =
            internTypeData(input, type::semantic::TypeData(type::semantic::FixedArrayTypeData{
                                      mismatch.elementType, mismatch.actualLength}));
        ZC_IF_SOME(actualType, actual) {
          return BodyCheckingResult(attachRecoveryLedger(
              rejectTypeMismatch(site, ownerOrdinal, mismatch.expected, actualType), input,
              factStoreBrands));
        }
      }
    }
  }
  return BodyCheckingResult(rejectInvariant(
      signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
      zc::none, site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Aggregate)));
}

CheckOutcome BodyCheckingContext::checkTupleLiteral(const BodyProductionSite& site,
                                                    TypeHint& producedType) {
  auto built = buildTupleLiteral(input, site.node, nodeTypes.asPtr());
  if (built == zc::none) {
    ZC_IF_SOME(drained, drainUnsupportedBodyConstruct(site, input, factStoreBrands)) {
      return zc::mv(drained);
    }
    return BodyCheckingResult(rejectInvariant(
        signature::CheckerInvariantKind::MissingRequiredFact, module, site.key.schemaPreorder,
        zc::none, site.node, site.key.sourceSpan.clone(), factPath(CheckedFactGroup::Aggregate)));
  }
  ZC_IF_SOME(value, built) {
    producedType = value.type;
    aggregates.add(checked::AggregateFactMap::Entry{
        site.node,
        checked::CheckedAggregateFact{site.node, checked::AggregateKind(checked::TupleAggregate{}),
                                      value.type, zc::mv(value.elements),
                                      site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
  }
  return {};
}

CheckOutcome BodyCheckingContext::checkEnumVariantValue(const BodyProductionSite& site,
                                                        TypeHint& producedType) {
  // A qualified enum variant access `Enum::Variant`. The variant must be
  // a unit variant (empty payload); the enum type is the produced type.
  // The variant discriminant is emitted as an integer literal fact so the
  // HIR builder can lower it to a scalar constant.
  auto shape = enumVariantValueShape(input, site.node);
  if (shape == zc::none) { return rejectUnsupported(site); }
  ZC_IF_SOME(value, shape) {
    producedType = value.enumType;
    auto magnitude = signature::CanonicalInteger::fromScalar(signature::IntegerSign::NonNegative,
                                                             value.discriminant);
    literals.add(checked::LiteralFactMap::Entry{
        site.node,
        checked::CheckedLiteralFact{site.node,
                                    signature::CanonicalConstValue::integer(zc::mv(magnitude)),
                                    value.enumType, site.key.sourceSpan.clone()},
        zc::Array<uint8_t>()});
    ZC_IF_SOME(declared, ownerLocalInitializerDeclaredType(input.boundModule, input.identities,
                                                           input.semanticTypes, site.node,
                                                           &input.importedSignatures)) {
      const auto produced = ZC_ASSERT_NONNULL(producedType);
      if (declared != produced) {
        ZC_IF_SOME(erasure, checkDynErase(site, site.node, produced, declared,
                                          checked::CoercionSite::AnnotatedInitializer)) {
          return zc::mv(erasure);
        }
        ZC_IF_SOME(owner, enclosingBodyOwner(input.boundModule, site.node)) {
          ZC_IF_SOME(ordinal, definitionPreorder(input.boundModule, owner)) {
            return BodyCheckingResult(attachRecoveryLedger(
                rejectTypeMismatch(site, ordinal, declared, produced), input, factStoreBrands));
          }
        }
      }
    }
  }
  return {};
}

}  // namespace zomlang::compiler::checker::body::detail
