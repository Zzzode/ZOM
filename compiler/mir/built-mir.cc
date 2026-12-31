// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mir/built-mir.h"

#include "compiler/basic/crypto/sha256.h"
#include "compiler/basic/sort.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/body/marker-proof.h"
#include "compiler/checker/core/marker-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/identity/canonical/canonical-encoder.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/ir/diagnostics/ir-failure.h"
#include "compiler/mir/build/recursive-mir-builder.h"
#include "compiler/mir/built-mir-internal.h"
#include "compiler/mir/mir-unsafe-scopes.h"
#include "compiler/type/error-union-type.h"
#include "compiler/type/semantic-type-store.h"
#include "zc/core/map.h"

namespace zomlang::compiler::mir {

namespace {

bool lessBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) noexcept {
  const size_t shared = left.size() < right.size() ? left.size() : right.size();
  for (size_t index = 0; index < shared; ++index) {
    if (left[index] != right[index]) return left[index] < right[index];
  }
  return left.size() < right.size();
}

identity::IdentityInvariant invalidIdentity(identity::IdentityAllocationPhase phase,
                                            uint32_t ordinal) {
  zc::Maybe<zc::Array<uint8_t>> noKey;
  zc::Maybe<identity::UnbrandedSourceRange> noRange;
  auto invariant = identity::IdentityInvariant::from(
      identity::IdentityInvariantKind::InvalidHandle, phase, zc::mv(noKey), zc::mv(noRange),
      identity::IdentityApiSite::HandleLookup, ordinal);
  ZC_IF_SOME(value, invariant) { return zc::mv(value); }
  ZC_UNREACHABLE
}

class AuthorityIdentityResolver final : public ir::IrFailureIdentityResolver {
public:
  explicit AuthorityIdentityResolver(const checker::CheckerIdentityAuthority& identities) noexcept
      : identities(identities) {}

  ir::ExpandedIrIdentityResult expand(identity::ModuleId module) const override {
    auto key = identities.module(module);
    if (key == zc::none) {
      return ir::RejectedIrIdentityValue{
          invalidIdentity(identity::IdentityAllocationPhase::Module, 0)};
    }
    ZC_IF_SOME(value, key) {
      auto expanded = ir::ExpandedIrIdentity::from(value.key().encode());
      ZC_IF_SOME(bytes, expanded) { return ir::ExpandedIrIdentityValue{zc::mv(bytes)}; }
    }
    return ir::RejectedIrIdentityValue{
        invalidIdentity(identity::IdentityAllocationPhase::Encoding, 0)};
  }

  ir::ExpandedIrIdentityResult expand(identity::DefId definition) const override {
    auto key = identities.definition(definition);
    if (key == zc::none) {
      return ir::RejectedIrIdentityValue{
          invalidIdentity(identity::IdentityAllocationPhase::Definition, 0)};
    }
    ZC_IF_SOME(value, key) {
      auto expanded = ir::ExpandedIrIdentity::from(value.key().encode());
      ZC_IF_SOME(bytes, expanded) { return ir::ExpandedIrIdentityValue{zc::mv(bytes)}; }
    }
    return ir::RejectedIrIdentityValue{
        invalidIdentity(identity::IdentityAllocationPhase::Encoding, 0)};
  }

  ir::ExpandedIrIdentityResult expand(ir::InstanceId) const override {
    return ir::RejectedIrIdentityValue{
        invalidIdentity(identity::IdentityAllocationPhase::Definition, 0)};
  }

private:
  const checker::CheckerIdentityAuthority& identities;
};

template <typename VerifiedValue>
ir::IrOperationResult<VerifiedValue> rejectMir(
    ir::IrFailurePhase phase, ir::IrFailureKind kind, identity::ModuleId module,
    zc::Maybe<identity::DefId> definition, const checker::CheckerIdentityAuthority& identities,
    uint32_t ordinal, zc::Vector<uint32_t>&& fieldPath = zc::Vector<uint32_t>()) {
  AuthorityIdentityResolver resolver(identities);
  if (definition == zc::none) {
    zc::Vector<identity::IdentityInvariant> failures;
    failures.add(invalidIdentity(identity::IdentityAllocationPhase::Definition, ordinal));
    auto sorted = ir::SortedIdentityInvariantFacts::from(zc::mv(failures));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<VerifiedValue>::identityInvariantRejected(zc::mv(values));
    }
    ZC_UNREACHABLE
  }
  identity::DefId owner;
  ZC_IF_SOME(value, definition) { owner = value; }
  auto fallback = ir::IrFailureFallbackContext::from(phase, ir::IrFailureOwner::definition(owner));
  ZC_IREQUIRE(fallback != zc::none, "Built MIR failure fallback must be legal");
  zc::Maybe<ir::IrFailureSite> noSite;
  zc::Maybe<identity::SourceSpan> noSpan;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::IrInvariantRejected, phase, kind, ir::IrFailureOwner::definition(owner),
      zc::mv(noSite), ir::IrFailureDetail::none(), zc::mv(noSpan), zc::mv(fieldPath), ordinal);
  ZC_IF_SOME(fallbackValue, fallback) {
    auto admitted = ir::IrFailureFactory::admit(zc::mv(descriptor), fallbackValue, resolver);
    if (admitted.is<ir::IdentityRejectedIrFailureDescriptor>()) {
      zc::Vector<identity::IdentityInvariant> failures;
      failures.add(zc::mv(admitted).get<ir::IdentityRejectedIrFailureDescriptor>().failure);
      auto sorted = ir::SortedIdentityInvariantFacts::from(zc::mv(failures));
      ZC_IF_SOME(values, sorted) {
        return ir::IrOperationResult<VerifiedValue>::identityInvariantRejected(zc::mv(values));
      }
      ZC_UNREACHABLE
    }
    zc::Vector<ir::IrFailureFact> failures;
    if (admitted.is<ir::AcceptedIrFailureDescriptor>()) {
      failures.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
    } else {
      failures.add(zc::mv(admitted).get<ir::FallbackIrFailureDescriptor>().fact);
    }
    auto sorted = ir::SortedIrInvariantFailureFacts::from(zc::mv(failures));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<VerifiedValue>::irInvariantRejected(zc::mv(values));
    }
  }
  ZC_UNREACHABLE
}

// Fails Mir construction as a per-definition *capability* rejection projected
// to a user diagnostic, rather than as an internal invariant. Used for
// type-checked source constructs the current MIR lowering slice cannot emit
// (RFC 0048); definition owner with no site is legal at MirConstruction.
template <typename VerifiedValue>
ir::IrOperationResult<VerifiedValue> rejectMirCapability(
    ir::IrFailureKind kind, identity::DefId definition,
    const checker::CheckerIdentityAuthority& identities, zc::Maybe<identity::SourceSpan> span) {
  AuthorityIdentityResolver resolver(identities);
  auto fallback = ir::IrFailureFallbackContext::from(ir::IrFailurePhase::MirConstruction,
                                                     ir::IrFailureOwner::definition(definition));
  ZC_IREQUIRE(fallback != zc::none, "Mir capability failure fallback must be legal");
  zc::Maybe<ir::IrFailureSite> noSite;
  auto descriptor = ir::IrFailureDescriptor::decoded(
      ir::IrRejectedBranch::CapabilityRejected, ir::IrFailurePhase::MirConstruction, kind,
      ir::IrFailureOwner::definition(definition), zc::mv(noSite), ir::IrFailureDetail::none(),
      zc::mv(span), zc::Vector<uint32_t>(), 0);
  ZC_IF_SOME(fallbackValue, fallback) {
    auto admitted = ir::IrFailureFactory::admit(zc::mv(descriptor), fallbackValue, resolver);
    ZC_IREQUIRE(admitted.is<ir::AcceptedIrFailureDescriptor>(),
                "Mir capability rejection must admit without identity expansion");
    zc::Vector<ir::IrFailureFact> facts;
    facts.add(zc::mv(admitted).get<ir::AcceptedIrFailureDescriptor>().fact);
    auto sorted = ir::SortedCapabilityFailureFacts::from(zc::mv(facts));
    ZC_IF_SOME(values, sorted) {
      return ir::IrOperationResult<VerifiedValue>::capabilityRejected(zc::mv(values));
    }
  }
  ZC_UNREACHABLE
}

zc::Maybe<identity::DefId> firstDefinition(const hir::VerifiedHirModule& module) {
  if (module.declarations().size() != 0) return module.declarations()[0].definition;
  if (module.functions().size() != 0) return module.functions()[0].definition;
  return zc::none;
}

MirLocalId localId(uint32_t ordinal) {
  auto value = MirLocalId::fromOrdinal(ordinal);
  ZC_IF_SOME(id, value) { return id; }
  ZC_UNREACHABLE
}

MirSourceScopeId scopeId(uint32_t ordinal) {
  auto value = MirSourceScopeId::fromOrdinal(ordinal);
  ZC_IF_SOME(id, value) { return id; }
  ZC_UNREACHABLE
}

MirBlockId blockId(uint32_t ordinal) {
  auto value = MirBlockId::fromOrdinal(ordinal);
  ZC_IF_SOME(id, value) { return id; }
  ZC_UNREACHABLE
}

struct PendingMirFunction final {
  MirFunction function;
  zc::Array<uint8_t> ownerKey;
};

void sortFunctions(zc::Vector<PendingMirFunction>& functions) {
  basic::stableSort(functions.asPtr(), [](const auto& left, const auto& right) {
    return lessBytes(left.ownerKey.asPtr(), right.ownerKey.asPtr());
  });
}

bool validBuiltMirInput(const hir::VerifiedHirModule& hirModule,
                        const checker::body::BodyCheckingInput& body) {
  const auto copy = body.standardMarkers.definition(source::core::CoreSemanticRole::Copy);
  return copy.isValid() && body.boundModule.semanticContext() == hirModule.semanticContext() &&
         body.boundModule.module() == hirModule.module() &&
         body.identities.semanticContext() == hirModule.semanticContext() &&
         body.identities.fingerprint().digest() == hirModule.contextFingerprint().digest();
}

}  // namespace

/// \brief Extracts the result type from an operand.
static identity::SemanticTypeId operandResultType(const MirOperand& operand) {
  if (operand.kind() == MirOperandKind::Constant) { return operand.constantValue().type; }
  return operand.place().resultType();
}

/// \brief Extracts the result type from an rvalue.
static identity::SemanticTypeId rvalueResultType(const MirRvalue& rvalue) {
  switch (rvalue.kind()) {
    case MirRvalueKind::Use:
      return operandResultType(rvalue.useValue().operand);
    case MirRvalueKind::NominalAggregate:
      return rvalue.nominalAggregateValue().type;
    case MirRvalueKind::TupleAggregate:
      return rvalue.tupleAggregateValue().type;
    case MirRvalueKind::ArrayAggregate:
      return rvalue.arrayAggregateValue().type;
    case MirRvalueKind::ClosureEnvironment:
      return rvalue.closureEnvironmentValue().resultType;
    case MirRvalueKind::TakeClosureEnvironment:
      return rvalue.takeClosureEnvironmentValue().resultType;
    case MirRvalueKind::Comparison:
      return rvalue.comparisonValue().resultType;
    case MirRvalueKind::Arithmetic:
      return rvalue.arithmeticValue().resultType;
    case MirRvalueKind::PointerCast:
      return rvalue.pointerCastValue().targetType;
    case MirRvalueKind::Erase:
      return rvalue.eraseValue().targetType;
    case MirRvalueKind::ErrorUnion:
      return rvalue.errorUnionValue().unionType;
    case MirRvalueKind::ExtractField:
      return rvalue.extractFieldValue().resultType;
    case MirRvalueKind::Discriminant:
      return rvalue.discriminantValue().resultType;
    case MirRvalueKind::FunctionAddress:
      return rvalue.functionAddressValue().resultType;
    case MirRvalueKind::GlobalLoad:
      return rvalue.globalLoadValue().resultType;
    case MirRvalueKind::GlobalAddr:
      return rvalue.globalAddrValue().resultType;
  }
  ZC_UNREACHABLE
}

static zc::Maybe<const checker::signature::SemanticSignature&> findSignature(
    const checker::body::BodyCheckingInput& input, identity::DefId definition) {
  for (const auto& signature : input.signatureFacts.signatures()) {
    if (signature.definition == definition) return signature;
  }
  ZC_IF_SOME(signature, input.importedSignatures.lookupDefinition(definition)) { return signature; }
  return input.importedSignatures.supportDefinition(definition);
}

static bool validEnumPayload(const checker::body::BodyCheckingInput& input,
                             const type::semantic::NominalTypeData& nominal,
                             const MirPositionalFieldProjection& field) {
  using checker::signature::EnclosedSignatureScope;
  using checker::signature::EnumVariantSignature;
  const auto found = findSignature(input, field.variant);
  if (found == zc::none) return false;
  const auto& signature = ZC_ASSERT_NONNULL(found);
  const auto& scope = signature.scope.variant();
  const auto& payload = signature.payload.variant();
  if (!scope.is<EnclosedSignatureScope>() ||
      scope.get<EnclosedSignatureScope>().owner != nominal.definition ||
      !payload.is<EnumVariantSignature>()) {
    return false;
  }
  const auto& elements = payload.get<EnumVariantSignature>().payload;
  return field.index <= elements.size() &&
         (nominal.arguments.size() != 0 || elements[field.index - 1] == field.resultType);
}

bool verifyMirStructure(const MirFunction& function, MirStructureTypes semanticTypes) {
  const auto& input = semanticTypes.checkerInput;
  const auto& types = semanticTypes.store;
  const auto validType = [&](identity::SemanticTypeId id) {
    ZC_IF_SOME(store, types) { return store.get(id).is<type::SemanticTypeLookup>(); }
    return id.isValid();
  };
  const auto taskCarrier = [&](identity::SemanticTypeId id, bool allowsNominal) {
    ZC_IF_SOME(store, types) {
      auto found = store.get(id);
      if (!found.is<type::SemanticTypeLookup>()) return false;
      const auto& data = found.get<type::SemanticTypeLookup>().data();
      return data.primitiveKind() == type::semantic::PrimitiveKind::I64 ||
             (allowsNominal && data.tag() == type::semantic::TypeDataTag::Nominal);
    }
    return id.isValid();
  };
  const auto validDefinition = [&](identity::DefId id) {
    ZC_IF_SOME(store, types) { return id.belongsTo(store.context()); }
    return id.isValid();
  };
  if (!validType(function.resultType)) { return false; }
  // Dense contiguous ordinals: ids are 1-indexed and match vector position.
  for (size_t i = 0; i < function.sourceScopes.size(); ++i) {
    if (function.sourceScopes[i].id != scopeId(static_cast<uint32_t>(i + 1))) return false;
  }
  for (size_t i = 0; i < function.locals.size(); ++i) {
    if (function.locals[i].id != localId(static_cast<uint32_t>(i + 1))) return false;
  }
  for (size_t i = 0; i < function.blocks.size(); ++i) {
    if (function.blocks[i].id != blockId(static_cast<uint32_t>(i + 1))) return false;
  }
  const auto validScope = [&](MirSourceScopeId scope) {
    return scope.isValid() && scope.ordinal() <= function.sourceScopes.size();
  };
  for (const auto& scope : function.sourceScopes) {
    ZC_IF_SOME(parent, scope.parent) {
      if (!validScope(parent) || parent.ordinal() >= scope.id.ordinal()) return false;
    } else if (scope.id.ordinal() != 1) {
      return false;
    }
  }
  for (const auto& local : function.locals) {
    if (!validScope(local.sourceScope) || !validType(local.type)) return false;
  }
  for (const auto& block : function.blocks) {
    if (!validScope(block.sourceScope)) return false;
  }
  // Parameter locals must precede all non-parameter locals.
  bool seenNonParameter = false;
  for (const auto& local : function.locals) {
    if (local.kind == MirLocalKind::Parameter) {
      if (seenNonParameter) return false;
    } else {
      seenNonParameter = true;
    }
  }
  const auto entries = computeUnsafeScopeEntries(function);
  if (entries == zc::none) return false;
  const auto& blockEntries = ZC_ASSERT_NONNULL(entries);

  // StorageLive before first use: every non-parameter local must have a
  // StorageLive statement before any statement or terminator that references
  // it. This is a linear scan over block order; it is a conservative
  // approximation that catches missing StorageLive without a full dataflow
  // analysis (the ownership overlay in RFC 0007 owns precise liveness).
  zc::Vector<bool> storageLive;
  storageLive.resize(function.locals.size());
  for (size_t i = 0; i < function.locals.size(); ++i) {
    if (function.locals[i].kind == MirLocalKind::Parameter) {
      storageLive[i] = true;  // Parameters are live from entry.
    } else {
      storageLive[i] = false;
    }
  }
  const auto validLocal = [&](MirLocalId id) {
    return id.isValid() && id.ordinal() <= function.locals.size();
  };
  const auto liveLocal = [&](MirLocalId id) {
    return validLocal(id) && storageLive[id.ordinal() - 1];
  };
  size_t activeUnsafeScopes = 0;
  const auto checkPlace = [&](const MirPlace& place, bool allowRawDereference = true) {
    if (!liveLocal(place.local()) || !place.hasConsistentTypeChain() ||
        place.rootType() != function.locals[place.local().ordinal() - 1].type) {
      return false;
    }
    for (const auto& projection : place.projections()) {
      ZC_IF_SOME(store, types) {
        if (projection.kind() == MirProjectionKind::PositionalField) {
          const auto lookup = store.get(projection.inputType());
          if (!lookup.is<type::SemanticTypeLookup>()) return false;
          const auto& data = lookup.get<type::SemanticTypeLookup>().data();
          const auto& field = projection.positionalFieldValue();
          const auto index = field.index;
          if (data.is<type::semantic::TupleTypeData>()) {
            const auto& elements = data.get<type::semantic::TupleTypeData>().elements;
            if (field.variant.isValid() || index >= elements.size() ||
                elements[index] != projection.resultType()) {
              return false;
            }
          } else if (data.is<type::semantic::FixedArrayTypeData>()) {
            const auto& array = data.get<type::semantic::FixedArrayTypeData>();
            if (field.variant.isValid() || index >= array.length ||
                projection.resultType() != array.element) {
              return false;
            }
          } else if (data.is<type::semantic::ObjectTypeData>()) {
            const auto& fields = data.get<type::semantic::ObjectTypeData>().fields;
            if (field.variant.isValid() || index >= fields.size() ||
                fields[index].presence != type::semantic::FieldPresence::Required ||
                projection.resultType() != fields[index].type) {
              return false;
            }
          } else if (data.is<type::semantic::UnionTypeData>()) {
            const auto& alternatives = data.get<type::semantic::UnionTypeData>().alternatives;
            if (field.variant.isValid() || index >= alternatives.size() ||
                projection.resultType() != alternatives[index]) {
              return false;
            }
          } else {
            if (!data.is<type::semantic::NominalTypeData>() || index == 0 ||
                !validDefinition(field.variant)) {
              return false;
            }
            ZC_IF_SOME(bodyInput, input) {
              if (!validEnumPayload(bodyInput, data.get<type::semantic::NominalTypeData>(),
                                    field)) {
                return false;
              }
            }
          }
        }
        if (projection.kind() == MirProjectionKind::Dereference) {
          const auto input = store.get(projection.inputType());
          if (!input.is<type::SemanticTypeLookup>()) return false;
          const auto& type = input.get<type::SemanticTypeLookup>().data();
          const auto& access = projection.dereferenceValue().rawAccess;
          if (type.is<type::semantic::RawPointerTypeData>()) {
            if (!allowRawDereference || activeUnsafeScopes == 0 || access == zc::none ||
                ZC_ASSERT_NONNULL(access).file != function.sourceSpan.file ||
                ZC_ASSERT_NONNULL(access).byteStart >= ZC_ASSERT_NONNULL(access).byteEnd ||
                ZC_ASSERT_NONNULL(access).byteEnd > function.sourceSpan.byteEnd ||
                type.get<type::semantic::RawPointerTypeData>().pointee != projection.resultType()) {
              return false;
            }
          } else if (access != zc::none) {
            return false;
          }
        }
      }
      if (!projection.isStructurallyValid() || !validType(projection.resultType()) ||
          (projection.kind() == MirProjectionKind::Index &&
           !liveLocal(projection.indexValue().index)) ||
          (projection.kind() == MirProjectionKind::Field &&
           !validDefinition(projection.fieldValue().field)) ||
          (projection.kind() == MirProjectionKind::Downcast &&
           !validDefinition(projection.downcastValue().variant))) {
        return false;
      }
    }
    return true;
  };
  const auto checkOperand = [&](const MirOperand& operand) {
    if (operand.kind() == MirOperandKind::Constant) return validType(operand.constantValue().type);
    return checkPlace(operand.place());
  };
  const auto checkCallEffect = [&](const MirCallEffect& effect) {
    ZC_IF_SOME(local, effect.activatedMutableReceiver()) { return liveLocal(local); }
    return true;
  };
  const auto checkTuple = [&](identity::SemanticTypeId type,
                              zc::ArrayPtr<const MirOperand> elements) {
    for (const auto& element : elements) {
      if (!checkOperand(element)) return false;
    }
    ZC_IF_SOME(store, types) {
      const auto found = store.get(type);
      if (!found.is<type::SemanticTypeLookup>()) return false;
      const auto& data = found.get<type::SemanticTypeLookup>().data();
      if (!data.is<type::semantic::TupleTypeData>()) return false;
      const auto& expected = data.get<type::semantic::TupleTypeData>().elements;
      if (elements.size() != expected.size()) return false;
      for (size_t index = 0; index < expected.size(); ++index) {
        if (operandResultType(elements[index]) != expected[index]) return false;
      }
    }
    return true;
  };
  const auto checkRvalue = [&](const MirRvalue& rvalue) -> bool {
    if (!validType(rvalueResultType(rvalue))) return false;
    switch (rvalue.kind()) {
      case MirRvalueKind::Use:
        return checkOperand(rvalue.useValue().operand);
      case MirRvalueKind::NominalAggregate: {
        for (const auto& element : rvalue.nominalAggregateValue().elements) {
          if (!checkOperand(element.operand)) return false;
        }
        return true;
      }
      case MirRvalueKind::TupleAggregate: {
        const auto& tuple = rvalue.tupleAggregateValue();
        return checkTuple(tuple.type, tuple.elements.asPtr());
      }
      case MirRvalueKind::ClosureEnvironment: {
        const auto& environment = rvalue.closureEnvironmentValue();
        return validDefinition(environment.closure) && !environment.elements.empty() &&
               environment.modes.size() == environment.elements.size() &&
               checkTuple(environment.resultType, environment.elements.asPtr());
      }
      case MirRvalueKind::TakeClosureEnvironment: {
        const auto& source = rvalue.takeClosureEnvironmentValue().source;
        return checkPlace(source, /*allowRawDereference=*/false);
      }
      case MirRvalueKind::ArrayAggregate: {
        const auto& array = rvalue.arrayAggregateValue();
        for (const auto& element : array.elements) {
          if (!checkOperand(element)) return false;
        }
        ZC_IF_SOME(store, types) {
          const auto found = store.get(array.type);
          if (!found.is<type::SemanticTypeLookup>()) return false;
          const auto& data = found.get<type::SemanticTypeLookup>().data();
          if (!data.is<type::semantic::FixedArrayTypeData>()) return false;
          const auto& expected = data.get<type::semantic::FixedArrayTypeData>();
          if (array.elements.size() != expected.length) return false;
          for (const auto& element : array.elements) {
            if (operandResultType(element) != expected.element) return false;
          }
        }
        return true;
      }
      case MirRvalueKind::Comparison:
        return checkOperand(rvalue.comparisonValue().left) &&
               checkOperand(rvalue.comparisonValue().right);
      case MirRvalueKind::Arithmetic:
        return checkOperand(rvalue.arithmeticValue().left) &&
               checkOperand(rvalue.arithmeticValue().right);
      case MirRvalueKind::PointerCast: {
        const auto& cast = rvalue.pointerCastValue();
        if (!checkOperand(cast.source) || cast.sourceType != operandResultType(cast.source) ||
            cast.sourceType == cast.targetType || !validType(cast.sourceType)) {
          return false;
        }
        ZC_IF_SOME(store, types) {
          return checker::checked::pointerCastKind(store, cast.sourceType, cast.targetType) ==
                 cast.kind;
        }
        return true;
      }
      case MirRvalueKind::Erase:
        return validType(rvalue.eraseValue().sourceType) &&
               checkOperand(rvalue.eraseValue().source);
      case MirRvalueKind::ErrorUnion: {
        const auto& construction = rvalue.errorUnionValue();
        if (!validType(construction.unionType) || !validType(construction.successType) ||
            !validType(construction.residualType) || !checkOperand(construction.payload)) {
          return false;
        }
        ZC_IF_SOME(store, types) {
          const auto found = store.get(construction.unionType);
          if (!found.is<type::SemanticTypeLookup>()) return false;
          const auto& data = found.get<type::SemanticTypeLookup>().data();
          if (!data.is<type::semantic::UnionTypeData>()) {
            // A degenerate direct-success construction names the success type
            // as its carrier. It has no residual role and no source lowering
            // emits it; retain the payload/tag agreement check only.
            return construction.tag == 0 && construction.successType == construction.unionType &&
                   construction.residualType == construction.unionType &&
                   operandResultType(construction.payload) == construction.successType;
          }
          const auto& alternatives = data.get<type::semantic::UnionTypeData>().alternatives;
          if (alternatives.size() < 2) return false;
          bool hasSuccess = false;
          for (const auto alternative : alternatives) {
            if (alternative == construction.successType) hasSuccess = true;
          }
          if (!hasSuccess) return false;
          if (construction.tag == 0) {
            return operandResultType(construction.payload) == construction.successType;
          }
          // A residual construction must cite the alternative's canonical tag.
          const auto shape = type::semantic::errorUnionShapeOfType(store, construction.unionType,
                                                                   construction.successType);
          if (shape == zc::none) return false;
          const auto tag = ZC_ASSERT_NONNULL(shape).tagFor(construction.residualType);
          return tag != zc::none && ZC_ASSERT_NONNULL(tag) == construction.tag &&
                 operandResultType(construction.payload) == construction.residualType;
        }
        return true;
      }
      case MirRvalueKind::ExtractField: {
        const auto& extract = rvalue.extractFieldValue();
        if (!checkOperand(extract.source)) return false;
        ZC_IF_SOME(store, types) {
          const auto found = store.get(operandResultType(extract.source));
          if (!found.is<type::SemanticTypeLookup>()) return false;
          const auto& data = found.get<type::SemanticTypeLookup>().data();
          if (data.is<type::semantic::TupleTypeData>()) {
            const auto& elements = data.get<type::semantic::TupleTypeData>().elements;
            return extract.fieldIndex < elements.size() &&
                   extract.resultType == elements[extract.fieldIndex];
          }
          if (data.is<type::semantic::UnionTypeData>()) {
            // Error-union payload extraction: field one is the active payload
            // slot and the result names the success or residual alternative.
            bool hasAlternative = false;
            for (const auto alternative : data.get<type::semantic::UnionTypeData>().alternatives) {
              if (alternative == extract.resultType) hasAlternative = true;
            }
            return extract.fieldIndex == 1 && hasAlternative;
          }
        }
        return true;
      }
      case MirRvalueKind::Discriminant: {
        const auto& tag = rvalue.discriminantValue();
        if (!checkPlace(tag.source)) return false;
        ZC_IF_SOME(store, types) {
          const auto source = store.get(tag.source.resultType());
          const auto result = store.get(tag.resultType);
          if (!source.is<type::SemanticTypeLookup>() || !result.is<type::SemanticTypeLookup>()) {
            return false;
          }
          const auto& sourceType = source.get<type::SemanticTypeLookup>().data();
          return (sourceType.is<type::semantic::UnionTypeData>() ||
                  sourceType.is<type::semantic::NominalTypeData>()) &&
                 result.get<type::SemanticTypeLookup>().data().primitiveKind() ==
                     type::semantic::PrimitiveKind::I32;
        }
        return true;
      }
      case MirRvalueKind::FunctionAddress: {
        const auto& address = rvalue.functionAddressValue();
        if (!validDefinition(address.function)) return false;
        ZC_IF_SOME(store, types) {
          const auto found = store.get(address.resultType);
          return found.is<type::SemanticTypeLookup>() &&
                 found.get<type::SemanticTypeLookup>()
                     .data()
                     .is<type::semantic::FunctionTypeData>();
        }
        return true;
      }
      case MirRvalueKind::GlobalLoad: {
        const auto& load = rvalue.globalLoadValue();
        return validDefinition(load.global) && validType(load.resultType);
      }
      case MirRvalueKind::GlobalAddr: {
        const auto& address = rvalue.globalAddrValue();
        if (!validDefinition(address.global) || !validType(address.resultType)) return false;
        identity::SemanticTypeId previous;
        for (const auto& projection : address.projections) {
          if (!projection.isStructurallyValid() || !validType(projection.inputType()) ||
              !validType(projection.resultType()) ||
              (previous.isValid() && projection.inputType() != previous)) {
            return false;
          }
          if (projection.kind() == MirProjectionKind::Field) {
            if (!validDefinition(projection.fieldValue().field)) return false;
          } else if (projection.kind() == MirProjectionKind::Index) {
            if (!liveLocal(projection.indexValue().index)) return false;
          } else {
            return false;
          }
          previous = projection.resultType();
        }
        ZC_IF_SOME(store, types) {
          const auto found = store.get(address.resultType);
          if (!found.is<type::SemanticTypeLookup>()) return false;
          const auto& data = found.get<type::SemanticTypeLookup>().data();
          if (!data.is<type::semantic::ReferenceTypeData>() ||
              data.get<type::semantic::ReferenceTypeData>().mutability !=
                  type::semantic::Mutability::Const) {
            return false;
          }
          if (previous.isValid() &&
              data.get<type::semantic::ReferenceTypeData>().referent != previous) {
            return false;
          }
        }
        return true;
      }
    }
    ZC_UNREACHABLE
  };
  for (const auto& block : function.blocks) {
    activeUnsafeScopes = blockEntries[block.id.ordinal() - 1].size();
    for (const auto& statement : block.statements) {
      if (statement.kind() == MirStatementKind::StorageLive ||
          statement.kind() == MirStatementKind::StorageDead) {
        const auto local = statement.storageLocal();
        if (!validLocal(local)) return false;
        if (statement.kind() == MirStatementKind::StorageLive) {
          storageLive[local.ordinal() - 1] = true;
        }
        continue;
      }
      if (statement.kind() == MirStatementKind::UnsafeScopeBoundary) {
        switch (statement.unsafeScopeBoundaryValue().kind) {
          case MirUnsafeScopeBoundaryKind::Enter:
            ++activeUnsafeScopes;
            break;
          case MirUnsafeScopeBoundaryKind::Exit:
            --activeUnsafeScopes;
            break;
        }
        continue;
      }
      if (statement.kind() == MirStatementKind::Assign) {
        const auto& assign = statement.assignmentValue();
        if (!checkPlace(assign.destination)) return false;
        if (!checkRvalue(assign.value)) return false;
        // Type agreement: the rvalue result type must match the destination.
        if (rvalueResultType(assign.value) != assign.destination.resultType()) return false;
        // Internal operand type agreement for binary rvalues: comparison and
        // arithmetic require same-typed operands, and arithmetic preserves the
        // operand type as its result.
        if (assign.value.kind() == MirRvalueKind::Comparison) {
          const auto& comp = assign.value.comparisonValue();
          if (operandResultType(comp.left) != operandResultType(comp.right)) return false;
        } else if (assign.value.kind() == MirRvalueKind::Arithmetic) {
          const auto& arith = assign.value.arithmeticValue();
          if (operandResultType(arith.left) != operandResultType(arith.right)) return false;
          if (arith.resultType != operandResultType(arith.left)) return false;
        }
      } else if (statement.kind() == MirStatementKind::BorrowCreation) {
        const auto& borrow = statement.borrowCreationValue();
        if (!checkPlace(borrow.destination)) return false;
        if (!checkPlace(borrow.source, /*allowRawDereference=*/false)) return false;
      } else if (statement.kind() == MirStatementKind::SetDiscriminant) {
        if (!checkPlace(statement.setDiscriminantValue().destination)) return false;
      } else if (statement.kind() == MirStatementKind::Deinitialize) {
        if (!checkPlace(statement.deinitializeValue().destination)) return false;
      }
    }
    // Terminator operand liveness and return type agreement.
    const auto& terminator = block.terminator;
    if (terminator.kind() == MirTerminatorKind::Return) {
      ZC_IF_SOME(value, terminator.returnValue().value) {
        if (!checkOperand(value)) return false;
        if (operandResultType(value) != function.resultType) return false;
      }
    } else if (terminator.kind() == MirTerminatorKind::Call) {
      const auto& call = terminator.callValue();
      for (const auto& argument : call.arguments) {
        if (!checkOperand(argument)) return false;
      }
      if (!checkPlace(call.destination) || !checkCallEffect(call.effect)) return false;
      ZC_IF_SOME(environment, call.effect.consumedClosureEnvironment()) {
        if (!liveLocal(environment)) return false;
      }
    } else if (terminator.kind() == MirTerminatorKind::SwitchInt) {
      if (!checkOperand(terminator.switchIntValue().discriminant)) return false;
    } else if (terminator.kind() == MirTerminatorKind::IndirectCall) {
      const auto& call = terminator.indirectCallValue();
      if (!checkOperand(call.receiver)) return false;
      for (const auto& argument : call.arguments) {
        if (!checkOperand(argument)) return false;
      }
      if (!checkPlace(call.destination) || !checkCallEffect(call.effect) ||
          call.effect.consumedClosureEnvironment() != zc::none) {
        return false;
      }
    } else if (terminator.kind() == MirTerminatorKind::CodePointerCall) {
      const auto& call = terminator.codePointerCallValue();
      if (!checkOperand(call.function)) return false;
      for (const auto& argument : call.arguments) {
        if (!checkOperand(argument)) return false;
      }
      if (!checkPlace(call.destination) || !checkCallEffect(call.effect) ||
          call.effect.consumedClosureEnvironment() != zc::none) {
        return false;
      }
      ZC_IF_SOME(store, types) {
        const auto found = store.get(operandResultType(call.function));
        if (!found.is<type::SemanticTypeLookup>()) return false;
        const auto& data = found.get<type::SemanticTypeLookup>().data();
        if (!data.is<type::semantic::FunctionTypeData>()) return false;
        const auto& signature = data.get<type::semantic::FunctionTypeData>();
        if (signature.parameters.size() > call.arguments.size() ||
            (signature.raises == zc::none && signature.success != call.destination.resultType()))
          return false;
        for (size_t index = 0; index < signature.parameters.size(); ++index) {
          if (signature.parameters[index] != operandResultType(call.arguments[index])) return false;
        }
      }
    } else if (terminator.kind() == MirTerminatorKind::TaskSpawn) {
      const auto& spawn = terminator.taskSpawnValue();
      if (!checkOperand(spawn.argument) || !checkPlace(spawn.destination) ||
          !taskCarrier(operandResultType(spawn.argument), false) ||
          !taskCarrier(spawn.destination.resultType(), true))
        return false;
    } else if (terminator.kind() == MirTerminatorKind::TaskJoin) {
      const auto& join = terminator.taskJoinValue();
      if (join.handle.kind() != MirOperandKind::Move || !checkOperand(join.handle) ||
          !checkPlace(join.destination) || !taskCarrier(operandResultType(join.handle), true) ||
          !taskCarrier(join.destination.resultType(), false))
        return false;
    }
  }
  return true;
}

MirRevisionId MirRevisionId::fromDigest(const identity::Sha256Digest& digest) noexcept {
  return MirRevisionId(digest);
}

zc::Maybe<zc::Array<uint8_t>> MirRevisionCodec::encodeBuiltFramed(
    const identity::Sha256Digest& contextFingerprint, zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const identity::Sha256Digest& checkedFactsRevision,
    const identity::Sha256Digest& dispatchFactsRevision,
    const identity::Sha256Digest& borrowEvidenceRevision,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalGlobals,
    zc::ArrayPtr<const uint8_t> initializationPlan) {
  if (expandedModuleKey.size() == 0) return zc::none;
  identity::CanonicalEncoder encoder;
  constexpr char domain[] = "zom.mir-revision";
  for (size_t index = 0; index + 1 < sizeof(domain); ++index) {
    encoder.encodeUint8(static_cast<uint8_t>(domain[index]));
  }
  encoder.encodeUint8(0x00);
  encoder.encodeDigest(contextFingerprint);
  encoder.encodeByteString(expandedModuleKey);
  encoder.encodeDigest(checkedFactsRevision);
  encoder.encodeDigest(dispatchFactsRevision);
  encoder.encodeDigest(borrowEvidenceRevision);
  encoder.encodeSequenceSize(canonicalFunctions.size());
  for (const auto& function : canonicalFunctions) {
    if (function.size() == 0) return zc::none;
    encoder.encodeByteString(function.asPtr());
  }
  encoder.encodeSequenceSize(canonicalGlobals.size());
  for (const auto& global : canonicalGlobals) {
    if (global.size() == 0) return zc::none;
    encoder.encodeByteString(global.asPtr());
  }
  if (initializationPlan.size() != 0) { encoder.encodeByteString(initializationPlan); }
  return encoder.finish();
}

zc::Maybe<zc::Array<uint8_t>> MirRevisionCodec::encodeBuilt(
    const identity::ContextFingerprint& contextFingerprint,
    zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const checker::checked::CheckedFactsRevision& checkedFactsRevision,
    const checker::dispatch::DispatchFactsRevision& dispatchFactsRevision,
    const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalGlobals,
    zc::ArrayPtr<const uint8_t> initializationPlan) {
  return encodeBuiltFramed(contextFingerprint.digest(), expandedModuleKey,
                           checkedFactsRevision.digest(), dispatchFactsRevision.digest(),
                           borrowEvidenceRevision.digest(), canonicalFunctions, canonicalGlobals,
                           initializationPlan);
}

zc::Maybe<MirRevisionId> MirRevisionCodec::computeBuilt(
    const identity::ContextFingerprint& contextFingerprint,
    zc::ArrayPtr<const uint8_t> expandedModuleKey,
    const checker::checked::CheckedFactsRevision& checkedFactsRevision,
    const checker::dispatch::DispatchFactsRevision& dispatchFactsRevision,
    const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalFunctions,
    zc::ArrayPtr<const zc::Array<uint8_t>> canonicalGlobals,
    zc::ArrayPtr<const uint8_t> initializationPlan) {
  auto bytes = encodeBuilt(contextFingerprint, expandedModuleKey, checkedFactsRevision,
                           dispatchFactsRevision, borrowEvidenceRevision, canonicalFunctions,
                           canonicalGlobals, initializationPlan);
  if (bytes == zc::none) return zc::none;
  ZC_IF_SOME(value, bytes) {
    auto digest = identity::sha256(value.asPtr());
    ZC_IF_SOME(hash, digest) { return MirRevisionId::fromDigest(hash); }
  }
  return zc::none;
}

BuiltMirCandidate::BuiltMirCandidate(const hir::VerifiedHirModule& sourceHir,
                                     zc::Vector<MirFunction>&& functions,
                                     zc::Vector<MirGlobalDeclaration>&& globals,
                                     zc::Array<uint8_t>&& initializationPlanBytes,
                                     MirRevisionId revision) noexcept
    : sourceHir(sourceHir),
      builtFunctions(zc::mv(functions)),
      builtGlobals(zc::mv(globals)),
      initializationPlanBytes(zc::mv(initializationPlanBytes)),
      revision(revision) {}

struct VerifiedBuiltMir::Impl final {
  Impl(identity::SemanticContextBrand semanticContext,
       identity::ContextFingerprint&& contextFingerprint,
       identity::CompilationUnitId compilationUnit, identity::CrateId crate,
       identity::ModuleId module,
       const checker::checked::CheckedFactsRevision& checkedFactsRevision,
       const checker::dispatch::DispatchFactsRevision& dispatchFactsRevision,
       const interface::borrow_evidence::BorrowEvidenceRevision& borrowEvidenceRevision,
       ownership::AdmittedBoundModule&& boundModule, checker::CheckerIdentityAuthority&& identities,
       interface::borrow_evidence::VerifiedBorrowEvidenceLease&& borrowEvidenceLease,
       interface::borrow_evidence::BorrowEvidenceRepositoryCapability&& borrowEvidenceCapability,
       zc::Vector<MirFunction>&& functions, zc::Vector<MirGlobalDeclaration>&& globals,
       zc::Array<uint8_t>&& initializationPlanBytes, MirRevisionId revision,
       const ir::SourceFileTable& sourceFiles)
      : boundModule(zc::mv(boundModule)),
        identities(zc::mv(identities)),
        semanticContext(semanticContext),
        contextFingerprint(zc::mv(contextFingerprint)),
        compilationUnit(compilationUnit),
        crate(crate),
        module(module),
        checkedFactsRevision(checkedFactsRevision),
        dispatchFactsRevision(dispatchFactsRevision),
        borrowEvidenceRevision(borrowEvidenceRevision),
        borrowEvidenceCapability(zc::mv(borrowEvidenceCapability)),
        functions(zc::mv(functions)),
        globals(zc::mv(globals)),
        initializationPlanBytes(zc::mv(initializationPlanBytes)),
        revision(revision),
        borrowEvidenceLease(zc::mv(borrowEvidenceLease)),
        sourceFileTable(sourceFiles) {}

  ownership::AdmittedBoundModule boundModule;
  checker::CheckerIdentityAuthority identities;
  identity::SemanticContextBrand semanticContext;
  identity::ContextFingerprint contextFingerprint;
  identity::CompilationUnitId compilationUnit;
  identity::CrateId crate;
  identity::ModuleId module;
  checker::checked::CheckedFactsRevision checkedFactsRevision;
  checker::dispatch::DispatchFactsRevision dispatchFactsRevision;
  interface::borrow_evidence::BorrowEvidenceRevision borrowEvidenceRevision;
  interface::borrow_evidence::BorrowEvidenceRepositoryCapability borrowEvidenceCapability;
  zc::Vector<MirFunction> functions;
  zc::Vector<MirGlobalDeclaration> globals;
  zc::Array<uint8_t> initializationPlanBytes;
  MirRevisionId revision;
  interface::borrow_evidence::VerifiedBorrowEvidenceLease borrowEvidenceLease;
  ir::SourceFileTable sourceFileTable;
};

VerifiedBuiltMir::VerifiedBuiltMir(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
VerifiedBuiltMir::~VerifiedBuiltMir() noexcept(false) = default;
VerifiedBuiltMir::VerifiedBuiltMir(VerifiedBuiltMir&&) noexcept = default;
VerifiedBuiltMir& VerifiedBuiltMir::operator=(VerifiedBuiltMir&&) noexcept = default;

const ir::SourceFileTable& VerifiedBuiltMir::sourceFiles() const noexcept {
  return impl->sourceFileTable;
}

identity::SemanticContextBrand VerifiedBuiltMir::semanticContext() const noexcept {
  return impl->semanticContext;
}

const identity::ContextFingerprint& VerifiedBuiltMir::contextFingerprint() const noexcept {
  return impl->contextFingerprint;
}

identity::CompilationUnitId VerifiedBuiltMir::compilationUnit() const noexcept {
  return impl->compilationUnit;
}
identity::CrateId VerifiedBuiltMir::crate() const noexcept { return impl->crate; }
identity::ModuleId VerifiedBuiltMir::module() const noexcept { return impl->module; }

const checker::checked::CheckedFactsRevision& VerifiedBuiltMir::checkedFactsRevision()
    const noexcept {
  return impl->checkedFactsRevision;
}

const checker::dispatch::DispatchFactsRevision& VerifiedBuiltMir::dispatchFactsRevision()
    const noexcept {
  return impl->dispatchFactsRevision;
}

const interface::borrow_evidence::BorrowEvidenceRevision& VerifiedBuiltMir::borrowEvidenceRevision()
    const noexcept {
  return impl->borrowEvidenceRevision;
}

const interface::borrow_evidence::VerifiedBorrowEvidenceLease&
VerifiedBuiltMir::borrowEvidenceLease() const noexcept {
  return impl->borrowEvidenceLease;
}

ownership::AdmittedBoundModule VerifiedBuiltMir::retainAdmittedBoundModule() const {
  return impl->boundModule.retain();
}

checker::CheckerIdentityAuthority VerifiedBuiltMir::retainIdentityAuthority() const {
  return impl->identities.clone();
}

interface::borrow_evidence::VerifiedBorrowEvidenceLease
VerifiedBuiltMir::retainBorrowEvidenceLease() const {
  return impl->borrowEvidenceLease.clone();
}

interface::borrow_evidence::BorrowEvidenceRepositoryCapability
VerifiedBuiltMir::retainBorrowEvidenceCapability() const {
  return impl->borrowEvidenceCapability.clone();
}

bool VerifiedBuiltMir::matchesBorrowEvidenceInput(
    const interface::borrow_evidence::VerifiedBorrowEvidenceLease& lease,
    const interface::borrow_evidence::BorrowEvidenceRepositoryCapability& capability)
    const noexcept {
  if (!impl->borrowEvidenceLease.matches(lease) ||
      !impl->borrowEvidenceCapability.matches(capability)) {
    return false;
  }
  const auto resolved = capability.lookup(lease);
  const auto embedded = impl->borrowEvidenceCapability.lookup(impl->borrowEvidenceLease);
  return resolved.isResolved() && embedded.isResolved() &&
         resolved.evidence().semanticContext() == embedded.evidence().semanticContext() &&
         resolved.evidence().contextFingerprint().digest() ==
             embedded.evidence().contextFingerprint().digest() &&
         resolved.evidence().module() == embedded.evidence().module() &&
         resolved.evidence().revision().digest() == embedded.evidence().revision().digest();
}

interface::borrow_evidence::BorrowEvidenceLookupResult VerifiedBuiltMir::borrowEvidence()
    const noexcept {
  return impl->borrowEvidenceCapability.lookup(impl->borrowEvidenceLease);
}

const MirRevisionId& VerifiedBuiltMir::revision() const noexcept { return impl->revision; }

zc::ArrayPtr<const MirFunction> VerifiedBuiltMir::functions() const noexcept {
  return impl->functions.asPtr();
}

zc::ArrayPtr<const MirGlobalDeclaration> VerifiedBuiltMir::globals() const noexcept {
  return impl->globals.asPtr();
}

zc::ArrayPtr<const uint8_t> VerifiedBuiltMir::initializationPlanRecord() const noexcept {
  return impl->initializationPlanBytes.asPtr();
}

zc::Maybe<zc::Array<uint8_t>> VerifiedBuiltMir::encodeFunctionRecord(
    const MirFunction& function, const type::SemanticTypeStore& semanticTypes,
    zc::Maybe<checker::checked::CheckedFactsRecordView> records) const {
  return detail::encodeFunction(function, module(), sourceFiles(), impl->identities, semanticTypes,
                                zc::mv(records));
}

zc::Maybe<zc::Array<uint8_t>> VerifiedBuiltMir::encodeGlobalRecord(
    const MirGlobalDeclaration& global, const type::SemanticTypeStore& semanticTypes) const {
  bool declared = false;
  for (const auto& moduleGlobal : impl->globals) {
    if (moduleGlobal.definition == global.definition) {
      declared = true;
      break;
    }
  }
  if (!declared) return zc::none;
  if (!detail::validateModuleGlobalReferences(impl->globals.asPtr(), impl->identities, module(),
                                              &global)) {
    return zc::none;
  }
  return detail::encodeGlobal(global, module(), impl->identities, semanticTypes);
}

ir::IrOperationResult<BuiltMirCandidate> BuiltMirBuilder::build(const BuiltMirInput& input) {
  const auto& hirModule = input.hir;
  const auto module = hirModule.module();
  const auto identities = hirModule.retainIdentityAuthority();
  const auto& semanticTypes = hirModule.semanticTypes();
  if (!validBuiltMirInput(hirModule, input.body)) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::InputRevisionMismatch, module,
                                        firstDefinition(hirModule), identities, 0);
  }
  auto proofInput = checker::marker::MarkerProofInput::from(input.body);
  if (proofInput == zc::none) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::InputRevisionMismatch, module,
                                        firstDefinition(hirModule), identities, 0);
  }
  checker::marker::MarkerProofEngine proofs(zc::mv(ZC_ASSERT_NONNULL(proofInput)));
  const auto copy = input.body.standardMarkers.definition(source::core::CoreSemanticRole::Copy);
  const auto borrowCapability = hirModule.borrowEvidenceCapability();
  const auto evidence = borrowCapability.lookup(hirModule.borrowEvidenceLease());
  if (!evidence.isResolved() ||
      evidence.evidence().revision().digest() != hirModule.borrowEvidenceRevision().digest() ||
      hirModule.borrowEvidenceLease().key().revision.digest() !=
          hirModule.borrowEvidenceRevision().digest()) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::InputRevisionMismatch, module,
                                        firstDefinition(hirModule), identities, 0);
  }

  zc::Vector<PendingMirFunction> pending;
  const auto collect =
      [&](identity::DefId definition,
          RecursiveMirResult result) -> zc::Maybe<ir::IrOperationResult<BuiltMirCandidate>> {
    if (result.is<UnsupportedHirConstruct>()) {
      return rejectMirCapability<BuiltMirCandidate>(
          ir::IrFailureKind::UnsupportedSourceConstruct, definition, identities,
          hirModule.sourceFiles().expand(result.get<UnsupportedHirConstruct>().span));
    }
    const auto owner = identities.definition(definition);
    if (owner == zc::none || result.is<InvalidHirInput>()) {
      return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                          ir::IrFailureKind::InvalidFact, module, definition,
                                          identities, static_cast<uint32_t>(pending.size() + 1));
    }
    pending.add(PendingMirFunction{zc::mv(result).get<MirFunction>(),
                                   ZC_ASSERT_NONNULL(owner).key().encode()});
    return zc::none;
  };
  zc::Vector<MirGlobalDeclaration> globals;
  for (const auto& declaration : hirModule.declarations()) {
    const bool immutableConstant =
        declaration.definitionKind == identity::DefinitionKind::Constant ||
        (declaration.definitionKind == identity::DefinitionKind::Static &&
         declaration.mutability == type::semantic::Mutability::Const);
    const bool mutableStatic = declaration.definitionKind == identity::DefinitionKind::Static &&
                               declaration.mutability == type::semantic::Mutability::Mutable;
    const bool external = declaration.visibility.kind() == hir::HirVisibilityKind::External;
    if ((!immutableConstant && !mutableStatic) || (mutableStatic && external) ||
        declaration.inferredType != declaration.declaredType) {
      return rejectMirCapability<BuiltMirCandidate>(
          ir::IrFailureKind::UnsupportedSourceConstruct, declaration.definition, identities,
          hirModule.sourceFiles().expand(declaration.sourceSpan));
    }
    zc::Vector<MirGlobalDependency> dependencies;
    for (const auto& dependency : declaration.dependencies) {
      dependencies.add(MirGlobalDependency{dependency.definition, dependency.digest});
    }
    MirGlobalDeclaration global;
    global.definition = declaration.definition;
    global.definitionKind = declaration.definitionKind;
    global.mutability = declaration.mutability;
    global.type = declaration.inferredType;
    ZC_IF_SOME(image, declaration.constantValue) { global.constantValue = image.clone(); }
    global.dependencies = zc::mv(dependencies);
    global.sourceOrdinal = declaration.sourceOrdinal;
    global.linkage = external ? MirGlobalLinkage::External : MirGlobalLinkage::Internal;
    global.visibility = external ? MirGlobalVisibility::External : MirGlobalVisibility::Module;
    if (mutableStatic) {
      auto runtime = hirModule.runtimeInitializers(declaration.initializer);
      if (runtime == zc::none) {
        return rejectMir<BuiltMirCandidate>(
            ir::IrFailurePhase::MirConstruction, ir::IrFailureKind::InvalidFact, module,
            declaration.definition, identities, static_cast<uint32_t>(globals.size() + 1));
      }
      if (!detail::populateRuntimeInitializer(ZC_ASSERT_NONNULL(runtime), declaration.inferredType,
                                              declaration.definition, global)) {
        return rejectMir<BuiltMirCandidate>(
            ir::IrFailurePhase::MirConstruction, ir::IrFailureKind::InvalidFact, module,
            declaration.definition, identities, static_cast<uint32_t>(globals.size() + 1));
      }
    }
    globals.add(zc::mv(global));
  }
  basic::stableSort(globals.asPtr(), [](const auto& left, const auto& right) {
    return left.sourceOrdinal < right.sourceOrdinal;
  });
  if (!detail::validateModuleGlobalReferences(globals.asPtr(), identities, module)) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::InvalidFact, module,
                                        firstDefinition(hirModule), identities, 0);
  }
  for (const auto& declaration : hirModule.functions()) {
    auto failure = collect(
        declaration.definition,
        buildRecursiveFunction(hirModule, declaration, identities, semanticTypes, proofs, copy));
    ZC_IF_SOME(rejected, failure) { return zc::mv(rejected); }
  }

  sortFunctions(pending);
  zc::Vector<MirFunction> functions;
  zc::Vector<zc::Array<uint8_t>> canonicalFunctions;
  for (auto& item : pending) {
    auto encoded = detail::encodeFunction(item.function, module, hirModule.sourceFiles(),
                                          identities, semanticTypes, input.records);
    if (encoded == zc::none) {
      return rejectMir<BuiltMirCandidate>(
          ir::IrFailurePhase::MirConstruction, ir::IrFailureKind::CanonicalCodecMismatch, module,
          item.function.owner, identities, static_cast<uint32_t>(functions.size() + 1));
    }
    ZC_IF_SOME(record, encoded) { canonicalFunctions.add(zc::mv(record)); }
    functions.add(zc::mv(item.function));
  }
  zc::Vector<zc::Array<uint8_t>> canonicalGlobals;
  for (size_t index = 0; index < globals.size(); ++index) {
    auto encoded = detail::encodeGlobal(globals[index], module, identities, semanticTypes);
    if (encoded == zc::none) {
      return rejectMir<BuiltMirCandidate>(
          ir::IrFailurePhase::MirConstruction, ir::IrFailureKind::CanonicalCodecMismatch, module,
          globals[index].definition, identities, static_cast<uint32_t>(index + 1));
    }
    ZC_IF_SOME(record, encoded) { canonicalGlobals.add(zc::mv(record)); }
  }
  auto moduleKey = identities.module(module);
  if (moduleKey == zc::none) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::InvalidFact, module,
                                        firstDefinition(hirModule), identities, 0);
  }
  zc::Maybe<zc::Array<uint8_t>> initializationPlanRecord;
  ZC_IF_SOME(key, moduleKey) {
    initializationPlanRecord = detail::encodeBuiltInitializationPlan(
        hirModule, key.key(), input.initializationPlan, identities);
  }
  if (initializationPlanRecord == zc::none) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::CanonicalCodecMismatch, module,
                                        firstDefinition(hirModule), identities, 0);
  }
  zc::Maybe<MirRevisionId> revision;
  ZC_IF_SOME(key, moduleKey) {
    auto expanded = key.key().encode();
    revision = MirRevisionCodec::computeBuilt(
        hirModule.contextFingerprint(), expanded.asPtr(), hirModule.checkedFactsRevision(),
        hirModule.dispatchFactsRevision(), hirModule.borrowEvidenceRevision(),
        canonicalFunctions.asPtr(), canonicalGlobals.asPtr(),
        ZC_ASSERT_NONNULL(initializationPlanRecord).asPtr());
  }
  if (revision == zc::none) {
    return rejectMir<BuiltMirCandidate>(ir::IrFailurePhase::MirConstruction,
                                        ir::IrFailureKind::CanonicalCodecMismatch, module,
                                        firstDefinition(hirModule), identities, 0);
  }
  ZC_IF_SOME(value, revision) {
    return ir::IrOperationResult<BuiltMirCandidate>::verified(
        BuiltMirCandidate(hirModule, zc::mv(functions), zc::mv(globals),
                          zc::mv(ZC_ASSERT_NONNULL(initializationPlanRecord)), value));
  }
  ZC_UNREACHABLE
}

ir::IrOperationResult<VerifiedBuiltMir> BuiltMirVerifier::verify(BuiltMirCandidate&& candidate,
                                                                 const BuiltMirInput& input) {
  const auto& hirModule = candidate.sourceHir;
  const auto module = hirModule.module();
  const auto identities = hirModule.retainIdentityAuthority();
  const MirStructureTypes semanticTypes{hirModule.semanticTypes(), input.body};
  if (&input.hir != &hirModule || !validBuiltMirInput(hirModule, input.body)) {
    return rejectMir<VerifiedBuiltMir>(ir::IrFailurePhase::BuiltMirVerification,
                                       ir::IrFailureKind::InputRevisionMismatch, module,
                                       firstDefinition(hirModule), identities, 0);
  }
  const auto borrowCapability = hirModule.borrowEvidenceCapability();
  const auto evidence = borrowCapability.lookup(hirModule.borrowEvidenceLease());
  const auto rejectModule = [&](ir::IrFailureKind kind) {
    return rejectMir<VerifiedBuiltMir>(ir::IrFailurePhase::BuiltMirVerification, kind, module,
                                       firstDefinition(hirModule), identities, 0);
  };
  auto moduleKey = identities.module(module);
  if (moduleKey == zc::none) return rejectModule(ir::IrFailureKind::InvalidFact);
  auto expectedPlanRecord = detail::encodeBuiltInitializationPlan(
      hirModule, ZC_ASSERT_NONNULL(moduleKey).key(), input.initializationPlan, identities);
  if (expectedPlanRecord == zc::none ||
      ZC_ASSERT_NONNULL(expectedPlanRecord).asPtr() != candidate.initializationPlanBytes.asPtr() ||
      !evidence.isResolved() ||
      evidence.evidence().revision().digest() != hirModule.borrowEvidenceRevision().digest() ||
      candidate.builtFunctions.size() != hirModule.functions().size()) {
    return rejectModule(ir::IrFailureKind::InputRevisionMismatch);
  }

  using identity::DefinitionKind;
  const auto& semanticStore = hirModule.semanticTypes();
  const auto importedSignature =
      [&](identity::DefId definition) -> zc::Maybe<const checker::signature::SemanticSignature&> {
    ZC_IF_SOME(found, input.body.importedSignatures.lookupDefinition(definition)) { return found; }
    return input.body.importedSignatures.supportDefinition(definition);
  };
  const auto importedImmutableLet = [&](identity::DefId definition, identity::SemanticTypeId type) {
    auto signature = importedSignature(definition);
    if (signature == zc::none) return false;
    if (ZC_ASSERT_NONNULL(signature).definitionKind != DefinitionKind::Static) return false;
    const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
    if (!payload.is<checker::signature::ValueSignature>()) return false;
    const auto& value = payload.get<checker::signature::ValueSignature>();
    return value.mutability == type::semantic::Mutability::Const && value.type == type;
  };
  zc::HashMap<identity::DefId, size_t> globalIndex;
  if (candidate.builtGlobals.size() != hirModule.declarations().size()) {
    return rejectModule(ir::IrFailureKind::AdditionalFact);
  }
  for (size_t index = 0; index < candidate.builtGlobals.size(); ++index) {
    const auto& global = candidate.builtGlobals[index];
    if (global.sourceOrdinal != index || globalIndex.find(global.definition) != zc::none ||
        identities.definition(global.definition) == zc::none) {
      return rejectModule(ir::IrFailureKind::InvalidFact);
    }
    globalIndex.insert(global.definition, index);
  }
  for (const auto& declaration : hirModule.declarations()) {
    auto found = globalIndex.find(declaration.definition);
    if (found == zc::none) return rejectModule(ir::IrFailureKind::InvalidFact);
    const auto& global = candidate.builtGlobals[ZC_ASSERT_NONNULL(found)];
    if (!detail::verifyGlobalDeclaration(declaration, global, hirModule, module, identities,
                                         semanticStore)) {
      return rejectModule(ir::IrFailureKind::InvalidFact);
    }
  }
  if (!detail::validateModuleGlobalReferences(candidate.builtGlobals.asPtr(), identities, module)) {
    return rejectModule(ir::IrFailureKind::InvalidFact);
  }
  zc::HashMap<identity::DefId, identity::SemanticTypeId> owners;
  for (const auto& function : hirModule.functions()) {
    owners.insert(function.definition, function.resultType);
  }
  zc::HashMap<identity::DefId, DefinitionKind> definitions;
  for (const auto& retained : identities.modules()) {
    const auto& inventory = retained.definitions();
    for (const auto& entry : inventory.identities().definitions()) {
      definitions.upsert(entry.handle(), entry.record().kind());
    }
    for (const auto& closure : inventory.closureDefinitions()) {
      definitions.upsert(closure.definition, DefinitionKind::Closure);
    }
  }
  zc::HashSet<identity::DefId> emittedFunctions;
  for (const auto& function : hirModule.functions()) {
    emittedFunctions.insert(function.definition);
  }
  zc::Maybe<const checker::checked::VerifiedCheckedFacts&> facts;
  ZC_IF_SOME(records, input.records) { facts = records.facts(); }
  zc::HashSet<identity::DefId> externalDefinitions;
  for (const auto& source : hirModule.calls()) {
    if (source.linkage == hir::HirLinkage::ExternalCdecl &&
        !externalDefinitions.contains(source.callee))
      externalDefinitions.insert(source.callee);
  }
  const auto validCallee = [&](const MirCallTerminator& call, ir::CompactSpan span) {
    const auto& callee = call.callee;
    if (callee.kind() == MirCallableIdentityKind::ExternalCdecl) {
      const auto declaration = definitions.find(callee.externalDefinition());
      if (call.effect.kind() != MirCallEffectKind::NoActivation || call.unwindTarget != zc::none ||
          declaration == zc::none || ZC_ASSERT_NONNULL(declaration) != DefinitionKind::Function)
        return false;
      for (const auto& source : hirModule.calls()) {
        if (source.linkage == hir::HirLinkage::ExternalCdecl && source.sourceSpan == span &&
            source.callee == callee.externalDefinition() &&
            source.resultType == call.destination.resultType() &&
            source.arguments.size() == call.arguments.size()) {
          for (size_t i = 0; i < call.arguments.size(); ++i) {
            if (source.arguments[i].type != operandResultType(call.arguments[i])) return false;
          }
          return true;
        }
      }
      return false;
    }
    if (callee.kind() == MirCallableIdentityKind::Source) {
      return !externalDefinitions.contains(callee.sourceValue()) &&
             definitions.find(callee.sourceValue()) != zc::none;
    }
    const auto instance = callee.instanceValue();
    ZC_IF_SOME(checked, facts) {
      return instance.isValid() && !externalDefinitions.contains(instance.definition()) &&
             definitions.find(instance.definition()) != zc::none &&
             checked.substitutionStore().contains(instance.substitution()) &&
             checked.witnessStore().contains(instance.witnesses());
    }
    return false;
  };
  for (size_t index = 0; index < candidate.builtFunctions.size(); ++index) {
    const auto& function = candidate.builtFunctions[index];
    const auto rejectFunction = [&](ir::IrFailureKind kind) {
      return rejectMir<VerifiedBuiltMir>(ir::IrFailurePhase::BuiltMirVerification, kind, module,
                                         function.owner, identities,
                                         static_cast<uint32_t>(index + 1));
    };
    auto owner = owners.findEntry(function.owner);
    if (owner == zc::none) { return rejectFunction(ir::IrFailureKind::AdditionalFact); }
    if (ZC_ASSERT_NONNULL(owner).value != function.resultType) {
      return rejectFunction(ir::IrFailureKind::InvalidFact);
    }
    const auto kind = definitions.find(function.owner);
    if (kind == zc::none || function.kind != MirFunctionKind::Function ||
        (ZC_ASSERT_NONNULL(kind) == DefinitionKind::Destructor) !=
            (function.sourceDefinitionKind == DefinitionKind::Destructor)) {
      return rejectFunction(ir::IrFailureKind::InvalidFact);
    }
    owners.erase(ZC_ASSERT_NONNULL(owner));
    const auto& sourceFiles = hirModule.sourceFiles();
    if (!verifyMirStructure(function, semanticTypes) ||
        !detail::verifyClosureBoundaries(function, hirModule) ||
        !sourceFiles.contains(function.sourceSpan)) {
      return rejectFunction(ir::IrFailureKind::InvalidFact);
    }
    for (const auto& scope : function.sourceScopes) {
      if (!sourceFiles.contains(scope.sourceSpan)) {
        return rejectFunction(ir::IrFailureKind::InvalidFact);
      }
    }
    for (const auto& local : function.locals) {
      if (!sourceFiles.contains(local.sourceSpan)) {
        return rejectFunction(ir::IrFailureKind::InvalidFact);
      }
    }
    for (const auto& block : function.blocks) {
      const auto& terminator = block.terminator;
      if (!sourceFiles.contains(terminator.sourceSpan())) {
        return rejectFunction(ir::IrFailureKind::InvalidFact);
      }
      for (const auto& statement : block.statements) {
        if (!sourceFiles.contains(statement.sourceSpan())) {
          return rejectFunction(ir::IrFailureKind::InvalidFact);
        }
        if (statement.kind() != MirStatementKind::Assign) continue;
        const auto& rvalue = statement.assignmentValue().value;
        if (rvalue.kind() == MirRvalueKind::GlobalLoad) {
          const auto& load = rvalue.globalLoadValue();
          auto found = globalIndex.find(load.global);
          if (found == zc::none) {
            if (!importedImmutableLet(load.global, load.resultType)) {
              return rejectFunction(ir::IrFailureKind::InvalidFact);
            }
          } else {
            const auto& global = candidate.builtGlobals[ZC_ASSERT_NONNULL(found)];
            const bool constantRead = global.mutability == type::semantic::Mutability::Const;
            const bool mutableRead = global.mutability == type::semantic::Mutability::Mutable &&
                                     global.runtimeInitialized;
            if (global.definitionKind != DefinitionKind::Static ||
                (!constantRead && !mutableRead) || global.type != load.resultType) {
              return rejectFunction(ir::IrFailureKind::InvalidFact);
            }
          }
        } else if (rvalue.kind() == MirRvalueKind::GlobalAddr) {
          const auto& address = rvalue.globalAddrValue();
          identity::SemanticTypeId current;
          auto found = globalIndex.find(address.global);
          if (found == zc::none) {
            auto signature = importedSignature(address.global);
            if (signature == zc::none) return rejectFunction(ir::IrFailureKind::InvalidFact);
            if (ZC_ASSERT_NONNULL(signature).definitionKind != DefinitionKind::Static) {
              return rejectFunction(ir::IrFailureKind::InvalidFact);
            }
            const auto& payload = ZC_ASSERT_NONNULL(signature).payload.variant();
            if (!payload.is<checker::signature::ValueSignature>()) {
              return rejectFunction(ir::IrFailureKind::InvalidFact);
            }
            const auto& value = payload.get<checker::signature::ValueSignature>();
            if (value.mutability != type::semantic::Mutability::Const) {
              return rejectFunction(ir::IrFailureKind::InvalidFact);
            }
            current = value.type;
          } else {
            const auto& global = candidate.builtGlobals[ZC_ASSERT_NONNULL(found)];
            if (global.definitionKind != DefinitionKind::Static ||
                global.mutability != type::semantic::Mutability::Const) {
              return rejectFunction(ir::IrFailureKind::InvalidFact);
            }
            current = global.type;
          }
          for (const auto& projection : address.projections) {
            if (projection.inputType() != current) {
              return rejectFunction(ir::IrFailureKind::InvalidFact);
            }
            current = projection.resultType();
          }
          const auto reference = semanticStore.get(address.resultType);
          if (!reference.is<type::SemanticTypeLookup>()) {
            return rejectFunction(ir::IrFailureKind::InvalidFact);
          }
          const auto& data = reference.get<type::SemanticTypeLookup>().data();
          if (!data.is<type::semantic::ReferenceTypeData>() ||
              data.get<type::semantic::ReferenceTypeData>().mutability !=
                  type::semantic::Mutability::Const ||
              data.get<type::semantic::ReferenceTypeData>().referent != current) {
            return rejectFunction(ir::IrFailureKind::InvalidFact);
          }
        }
      }
      if (terminator.kind() == MirTerminatorKind::Call &&
          !validCallee(terminator.callValue(), terminator.sourceSpan())) {
        return rejectFunction(ir::IrFailureKind::InvalidFact);
      }
      if (terminator.kind() == MirTerminatorKind::TaskSpawn) {
        const auto& entry = terminator.taskSpawnValue().entry;
        if (entry.kind() != MirCallableIdentityKind::Source ||
            !emittedFunctions.contains(entry.sourceValue())) {
          return rejectFunction(ir::IrFailureKind::InvalidFact);
        }
      }
    }
  }
  auto impl = zc::heap<VerifiedBuiltMir::Impl>(
      hirModule.semanticContext(), hirModule.contextFingerprint().clone(),
      hirModule.compilationUnit(), hirModule.crate(), module, hirModule.checkedFactsRevision(),
      hirModule.dispatchFactsRevision(), hirModule.borrowEvidenceRevision(),
      hirModule.retainAdmittedBoundModule(), hirModule.retainIdentityAuthority(),
      hirModule.borrowEvidenceLease().clone(), hirModule.borrowEvidenceCapability(),
      zc::mv(candidate.builtFunctions), zc::mv(candidate.builtGlobals),
      zc::mv(candidate.initializationPlanBytes), candidate.revision, hirModule.sourceFiles());
  return ir::IrOperationResult<VerifiedBuiltMir>::verified(VerifiedBuiltMir(zc::mv(impl)));
}

}  // namespace zomlang::compiler::mir
