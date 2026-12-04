// Copyright (c) 2026 Zode.Z. All rights reserved
// Licensed under the Apache License, Version 2.0. See the LICENSE file.

#include "compiler/type/semantic-type-key.h"

#include "compiler/identity/crypto/sha256.h"
#include "compiler/type/semantic-type-store.h"
#include "compiler/type/type-substitution.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/core/encoding.h"
#include "zc/core/memory.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::type::semantic {
namespace {

int compareBytes(zc::ArrayPtr<const uint8_t> left, zc::ArrayPtr<const uint8_t> right) {
  const auto count = zc::min(left.size(), right.size());
  for (size_t index = 0; index < count; ++index) {
    if (left[index] < right[index]) return -1;
    if (left[index] > right[index]) return 1;
  }
  return left.size() < right.size() ? -1 : left.size() > right.size() ? 1 : 0;
}

struct DefinitionEntry final {
  DefinitionEntry(identity::DefinitionKind kind, identity::DefinitionKey&& key)
      : kind(kind), key(zc::mv(key)) {}
  DefinitionEntry(DefinitionEntry&&) noexcept = default;
  DefinitionEntry& operator=(DefinitionEntry&&) noexcept = default;
  ZC_DISALLOW_COPY(DefinitionEntry);

  identity::DefinitionKind kind;
  identity::DefinitionKey key;
  identity::DefId id;
};

class StoreFixture final {
public:
  StoreFixture() {
    auto issuedContext = factory.issue();
    ZC_REQUIRE(issuedContext != zc::none);
    ZC_IF_SOME(value, issuedContext) { contextValue = value; }

    auto createdInterner = identity::IdentityInternerSet::create(factory, contextValue);
    ZC_REQUIRE(createdInterner != zc::none);
    ZC_IF_SOME(value, createdInterner) {
      identitiesValue = zc::heap<identity::IdentityInternerSet>(zc::mv(value));
    }
    buildIdentityAuthority();

    auto token = factory.issueSemanticTypeStoreConstructionToken(contextValue);
    ZC_REQUIRE(token != zc::none);
    ZC_IF_SOME(value, token) {
      semanticTypesValue = zc::heap<type::SemanticTypeStore>(zc::mv(value), *identitiesValue);
    }
  }

  identity::SemanticTypeId intern(TypeData&& data) {
    auto admission = semanticTypes().canonicalizeClosed(zc::mv(data));
    ZC_REQUIRE(admission.is<CanonicalTypeData>());
    auto result = semanticTypes().intern(zc::mv(admission.get<CanonicalTypeData>()));
    ZC_REQUIRE(result.is<type::SemanticTypeInterned>());
    return result.get<type::SemanticTypeInterned>().id;
  }

  identity::DefId definition(identity::DefinitionKind kind, size_t occurrence = 0) const {
    for (const auto& entry : definitions) {
      if (entry.kind != kind) continue;
      if (occurrence == 0) return entry.id;
      --occurrence;
    }
    ZC_FAIL_REQUIRE("semantic type test definition kind is not registered");
  }

  const identity::GenericParameterKey& parameter(size_t index = 0) const {
    return parameters[index];
  }

  zc::Vector<identity::DefId> orderedDefinitions(identity::DefinitionKind kind) const {
    zc::Vector<identity::DefId> result;
    for (const auto& entry : definitions) {
      if (entry.kind != kind) continue;
      auto bytes = entry.key.encode();
      size_t insertion = result.size();
      while (insertion > 0) {
        bool before = false;
        for (const auto& previous : definitions) {
          if (previous.id != result[insertion - 1]) continue;
          const auto previousBytes = previous.key.encode();
          before = compareBytes(bytes.asPtr(), previousBytes.asPtr()) < 0;
          break;
        }
        if (!before) break;
        --insertion;
      }
      result.add(entry.id);
      for (size_t index = result.size() - 1; index > insertion; --index) {
        const auto displaced = result[index - 1];
        result[index - 1] = result[index];
        result[index] = displaced;
      }
    }
    return result;
  }

  type::SemanticTypeStore& semanticTypes() { return *semanticTypesValue; }
  const type::SemanticTypeStore& semanticTypes() const { return *semanticTypesValue; }

private:
  void addDefinition(identity::DefinitionKind kind, uint32_t ordinal) {
    using namespace tests::test_identity_detail;
    auto nameSpace = identity::definitionNamespaceFor(kind);
    ZC_REQUIRE(nameSpace != zc::none);
    zc::Vector<identity::EnclosingStableOwnerKey> owners;
    zc::Maybe<identity::OverloadHeaderDigest> noOverloadDigest;
    zc::Maybe<identity::DefinitionIdentityRecord> record;
    ZC_IF_SOME(value, nameSpace) {
      record = identity::DefinitionIdentityRecord::from(
          module(), zc::mv(owners), kind, value,
          scalar<identity::DeclaredDefinitionName>(zc::str("definition", ordinal)),
          zc::mv(noOverloadDigest));
    }
    ZC_REQUIRE(record != zc::none);
    ZC_IF_SOME(value, record) {
      auto key = identity::DefinitionKey::compute(value);
      auto admitted = identitiesValue->internDefinition(contextValue, key, value);
      ZC_REQUIRE(admitted.is<identity::DefId>());
      DefinitionEntry entry(kind, zc::mv(key));
      entry.id = admitted.get<identity::DefId>();
      definitions.add(zc::mv(entry));
    }
  }

  void buildIdentityAuthority() {
    addDefinition(identity::DefinitionKind::Class, 0);
    addDefinition(identity::DefinitionKind::Interface, 1);
    addDefinition(identity::DefinitionKind::Interface, 2);
    addDefinition(identity::DefinitionKind::Interface, 3);
    addDefinition(identity::DefinitionKind::AssociatedType, 4);
    addDefinition(identity::DefinitionKind::AssociatedType, 5);
    for (uint32_t ordinal = 0; ordinal < 2; ++ordinal) {
      auto parameterRecord = identity::GenericParameterIdentityRecord::type(
          identity::StableGenericParameterOwnerKey::definition(definitions[0].key.clone()),
          ordinal);
      auto parameterKey = identity::GenericParameterKey::compute(parameterRecord);
      auto admitted =
          identitiesValue->internGenericParameter(contextValue, parameterKey, parameterRecord);
      ZC_REQUIRE(admitted.is<identity::GenericParameterId>());
      parameters.add(zc::mv(parameterKey));
    }
  }

  identity::SemanticContextFactory factory;
  identity::SemanticContextBrand contextValue;
  zc::Own<identity::IdentityInternerSet> identitiesValue;
  zc::Vector<DefinitionEntry> definitions;
  zc::Vector<identity::GenericParameterKey> parameters;
  zc::Own<type::SemanticTypeStore> semanticTypesValue;
};

identity::SemanticIdentifier identifier(zc::StringPtr text) {
  auto result = identity::SemanticIdentifier::fromCanonical(text);
  ZC_IF_SOME(value, result) { return zc::mv(value); }
  ZC_FAIL_REQUIRE("invalid canonical semantic identifier fixture");
}

zc::Vector<identity::SemanticTypeId> typeIds(identity::SemanticTypeId first,
                                             identity::SemanticTypeId second) {
  zc::Vector<identity::SemanticTypeId> result;
  result.add(first);
  result.add(second);
  return result;
}

ExistentialInterfaceData existentialInterface(identity::DefId definition) {
  zc::Vector<identity::SemanticTypeId> arguments;
  return ExistentialInterfaceData{definition, zc::mv(arguments)};
}

const SemanticTypeKey& keyFor(const StoreFixture& fixture, identity::SemanticTypeId id) {
  auto lookup = fixture.semanticTypes().get(id);
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  return lookup.get<type::SemanticTypeLookup>().key();
}

identity::Sha256Digest typeDigest(const StoreFixture& fixture, identity::SemanticTypeId id) {
  auto digest = identity::sha256(keyFor(fixture, id).bytes());
  return ZC_REQUIRE_NONNULL(digest);
}

identity::SemanticTypeId substituted(StoreFixture& fixture, identity::SemanticTypeId type,
                                     zc::ArrayPtr<const TypeSubstitution> mappings) {
  auto result = substituteType(fixture.semanticTypes(), type, mappings);
  ZC_REQUIRE(result.is<identity::SemanticTypeId>());
  return result.get<identity::SemanticTypeId>();
}

void expectExact(TypeData&& data, StoreFixture& fixture, zc::StringPtr expectedHex,
                 zc::StringPtr expectedDigest) {
  const auto id = fixture.intern(zc::mv(data));
  const auto& key = keyFor(fixture, id);
  ZC_EXPECT(zc::encodeHex(key.bytes()) == expectedHex);
  auto digest = identity::sha256(key.bytes());
  ZC_REQUIRE(digest != zc::none);
  ZC_IF_SOME(value, digest) { ZC_EXPECT(zc::encodeHex(value.bytes()) == expectedDigest); }
}

void expectTag(TypeData&& data, StoreFixture& fixture, TypeDataTag tag) {
  const auto id = fixture.intern(zc::mv(data));
  const auto& key = keyFor(fixture, id);
  ZC_REQUIRE(key.bytes().size() > 22);
  ZC_EXPECT(key.bytes()[22] == static_cast<uint8_t>(tag));
}

void expectRejected(TypeData&& data, StoreFixture& fixture, identity::IdentityInvariantKind kind) {
  auto result = fixture.semanticTypes().canonicalizeClosed(zc::mv(data));
  ZC_REQUIRE(result.is<identity::IdentityInvariant>());
  ZC_EXPECT(result.get<identity::IdentityInvariant>().kind() == kind);
}

}  // namespace

ZC_TEST("SemanticTypeKey.MatchesNormativeGoldenVectors") {
  StoreFixture fixture;
  expectExact(TypeData(PrimitiveTypeData{PrimitiveKind::I32}), fixture,
              "7a6f6d2e73656d616e7469632d747970652d6b6579000103"_zc,
              "edbd50f06b02d4d14baeb6b1f07fcf941d14b594724b927f96b3fae528fec5ed"_zc);

  const auto i32 = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));
  const auto null = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::Null}));
  expectExact(TypeData(UnionTypeData{typeIds(i32, null)}), fixture,
              "7a6f6d2e73656d616e7469632d747970652d6b6579000a0000000000000002"
              "edbd50f06b02d4d14baeb6b1f07fcf941d14b594724b927f96b3fae528fec5ed"
              "8e4496f86975b322fb87f6896637ef1fb76d612fc60620dcb5f2d8e51ef603f6"_zc,
              "42e735abe540d585817c10f7bd903f970c1d2f0f4448cea98687aab1368297fb"_zc);
}

ZC_TEST("SemanticTypeKey.CoversEveryClosedBranch") {
  StoreFixture fixture;
  const auto nominal = fixture.definition(identity::DefinitionKind::Class);
  const auto& parameter = fixture.parameter();
  const auto interface = fixture.definition(identity::DefinitionKind::Interface);
  const auto associated = fixture.definition(identity::DefinitionKind::AssociatedType);
  const auto i32 = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));
  const auto null = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::Null}));

  expectTag(TypeData(PrimitiveTypeData{PrimitiveKind::Bool}), fixture, TypeDataTag::Primitive);
  expectTag(TypeData(TupleTypeData{typeIds(i32, null)}), fixture, TypeDataTag::Tuple);

  zc::Vector<ObjectFieldData> fields;
  fields.add(
      ObjectFieldData{identifier("value"_zc), i32, Mutability::Mutable, FieldPresence::Optional});
  expectTag(TypeData(ObjectTypeData{zc::mv(fields)}), fixture, TypeDataTag::Object);
  expectTag(TypeData(DynamicArrayTypeData{i32}), fixture, TypeDataTag::DynamicArray);
  expectTag(TypeData(SliceTypeData{i32}), fixture, TypeDataTag::Slice);
  expectTag(TypeData(FixedArrayTypeData{i32, 0x0102030405060708ULL}), fixture,
            TypeDataTag::FixedArray);

  zc::Vector<identity::SemanticTypeId> parameters;
  parameters.add(i32);
  expectTag(TypeData(FunctionTypeData{zc::mv(parameters), null, i32}), fixture,
            TypeDataTag::Function);
  zc::Vector<identity::SemanticTypeId> arguments;
  arguments.add(i32);
  expectTag(TypeData(NominalTypeData{nominal, zc::mv(arguments)}), fixture, TypeDataTag::Nominal);
  expectTag(TypeData(TypeParameterTypeData{parameter.clone()}), fixture,
            TypeDataTag::TypeParameter);
  expectTag(TypeData(UnionTypeData{typeIds(i32, null)}), fixture, TypeDataTag::Union);
  expectTag(TypeData(IntersectionTypeData{typeIds(i32, null)}), fixture, TypeDataTag::Intersection);
  expectTag(TypeData(ReferenceTypeData{Mutability::Const, i32}), fixture, TypeDataTag::Reference);
  expectTag(TypeData(RawPointerTypeData{Mutability::Mutable, i32}), fixture,
            TypeDataTag::RawPointer);

  zc::Vector<ExistentialInterfaceData> additional;
  zc::Vector<identity::DefId> markers;
  zc::Vector<AssociatedTypeBindingData> bindings;
  bindings.add(AssociatedTypeBindingData{associated, i32});
  expectTag(TypeData(ExistentialTypeData{existentialInterface(interface), zc::mv(additional),
                                         zc::mv(markers), zc::mv(bindings)}),
            fixture, TypeDataTag::Existential);

  zc::Vector<identity::SemanticTypeId> interfaceArguments;
  interfaceArguments.add(i32);
  expectTag(TypeData(InterfaceBoundTypeData{
                InterfaceInstantiation{interface, zc::mv(interfaceArguments)}}),
            fixture, TypeDataTag::InterfaceBound);
  expectTag(TypeData(InterfaceSelfTypeData{interface}), fixture, TypeDataTag::InterfaceSelf);
}

ZC_TEST("SemanticTypeKey.RejectsInvalidTagsAndDegenerateShapes") {
  StoreFixture fixture;
  const auto i32 = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));
  expectRejected(TypeData(PrimitiveTypeData{static_cast<PrimitiveKind>(0)}), fixture,
                 identity::IdentityInvariantKind::InvalidClosedValue);
  expectRejected(TypeData(ReferenceTypeData{static_cast<Mutability>(0), i32}), fixture,
                 identity::IdentityInvariantKind::InvalidClosedValue);

  zc::Vector<ObjectFieldData> invalidFields;
  invalidFields.add(ObjectFieldData{identifier("value"_zc), i32, Mutability::Const,
                                    static_cast<FieldPresence>(0)});
  expectRejected(TypeData(ObjectTypeData{zc::mv(invalidFields)}), fixture,
                 identity::IdentityInvariantKind::InvalidClosedValue);

  zc::Vector<identity::SemanticTypeId> empty;
  expectRejected(TypeData(TupleTypeData{zc::mv(empty)}), fixture,
                 identity::IdentityInvariantKind::InvalidClosedValue);
  zc::Vector<identity::SemanticTypeId> oneTuple;
  oneTuple.add(i32);
  expectRejected(TypeData(TupleTypeData{zc::mv(oneTuple)}), fixture,
                 identity::IdentityInvariantKind::InvalidClosedValue);
  zc::Vector<identity::SemanticTypeId> oneUnion;
  oneUnion.add(i32);
  expectRejected(TypeData(UnionTypeData{zc::mv(oneUnion)}), fixture,
                 identity::IdentityInvariantKind::InvalidClosedValue);
}

ZC_TEST("SemanticTypeKey.RejectsNonCanonicalOrderingAndDuplicates") {
  StoreFixture fixture;
  const auto i32 = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));
  const auto null = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::Null}));
  expectRejected(TypeData(UnionTypeData{typeIds(null, i32)}), fixture,
                 identity::IdentityInvariantKind::NonCanonicalEncoding);
  expectRejected(TypeData(UnionTypeData{typeIds(i32, i32)}), fixture,
                 identity::IdentityInvariantKind::NonCanonicalEncoding);
  expectRejected(TypeData(IntersectionTypeData{typeIds(null, i32)}), fixture,
                 identity::IdentityInvariantKind::NonCanonicalEncoding);
  expectRejected(TypeData(IntersectionTypeData{typeIds(i32, i32)}), fixture,
                 identity::IdentityInvariantKind::NonCanonicalEncoding);

  zc::Vector<ObjectFieldData> reversedFields;
  reversedFields.add(
      ObjectFieldData{identifier("z"_zc), i32, Mutability::Const, FieldPresence::Required});
  reversedFields.add(
      ObjectFieldData{identifier("a"_zc), i32, Mutability::Const, FieldPresence::Required});
  expectRejected(TypeData(ObjectTypeData{zc::mv(reversedFields)}), fixture,
                 identity::IdentityInvariantKind::NonCanonicalEncoding);

  zc::Vector<ObjectFieldData> duplicateFields;
  duplicateFields.add(
      ObjectFieldData{identifier("a"_zc), i32, Mutability::Const, FieldPresence::Required});
  duplicateFields.add(
      ObjectFieldData{identifier("a"_zc), i32, Mutability::Mutable, FieldPresence::Optional});
  expectRejected(TypeData(ObjectTypeData{zc::mv(duplicateFields)}), fixture,
                 identity::IdentityInvariantKind::NonCanonicalEncoding);
}

ZC_TEST("SemanticTypeKey.RejectsNonCanonicalExistentialInputs") {
  StoreFixture fixture;
  const auto interfaces = fixture.orderedDefinitions(identity::DefinitionKind::Interface);
  const auto associated = fixture.orderedDefinitions(identity::DefinitionKind::AssociatedType);
  const auto i32 = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));
  ZC_REQUIRE(interfaces.size() == 3);
  ZC_REQUIRE(associated.size() == 2);

  zc::Vector<ExistentialInterfaceData> reversed;
  reversed.add(existentialInterface(interfaces[2]));
  reversed.add(existentialInterface(interfaces[1]));
  zc::Vector<identity::DefId> noMarkers;
  zc::Vector<AssociatedTypeBindingData> noBindings;
  expectRejected(TypeData(ExistentialTypeData{existentialInterface(interfaces[0]), zc::mv(reversed),
                                              zc::mv(noMarkers), zc::mv(noBindings)}),
                 fixture, identity::IdentityInvariantKind::NonCanonicalEncoding);

  zc::Vector<ExistentialInterfaceData> duplicatePrincipal;
  duplicatePrincipal.add(existentialInterface(interfaces[0]));
  zc::Vector<identity::DefId> duplicateMarkers;
  zc::Vector<AssociatedTypeBindingData> duplicateBindings;
  expectRejected(
      TypeData(ExistentialTypeData{existentialInterface(interfaces[0]), zc::mv(duplicatePrincipal),
                                   zc::mv(duplicateMarkers), zc::mv(duplicateBindings)}),
      fixture, identity::IdentityInvariantKind::NonCanonicalEncoding);

  // A single, distinct marker interface is a valid canonical existential
  // marker bound. intern() requires canonicalization to succeed and returns the
  // store id.
  {
    zc::Vector<ExistentialInterfaceData> noAdditional;
    zc::Vector<identity::DefId> oneMarker;
    oneMarker.add(interfaces[1]);
    zc::Vector<AssociatedTypeBindingData> markerBindings;
    auto id = fixture.intern(
        TypeData(ExistentialTypeData{existentialInterface(interfaces[0]), zc::mv(noAdditional),
                                     zc::mv(oneMarker), zc::mv(markerBindings)}));
    ZC_EXPECT(id != identity::SemanticTypeId());
  }

  // Markers must be in strictly ascending canonical order; an unsorted pair is
  // a non-canonical closed value.
  {
    zc::Vector<ExistentialInterfaceData> noAdditional;
    zc::Vector<identity::DefId> reversedMarkers;
    reversedMarkers.add(interfaces[2]);
    reversedMarkers.add(interfaces[1]);
    zc::Vector<AssociatedTypeBindingData> markerBindings;
    expectRejected(
        TypeData(ExistentialTypeData{existentialInterface(interfaces[0]), zc::mv(noAdditional),
                                     zc::mv(reversedMarkers), zc::mv(markerBindings)}),
        fixture, identity::IdentityInvariantKind::NonCanonicalEncoding);
  }

  // A duplicated marker is non-canonical.
  {
    zc::Vector<ExistentialInterfaceData> noAdditional;
    zc::Vector<identity::DefId> duplicateMarkers;
    duplicateMarkers.add(interfaces[1]);
    duplicateMarkers.add(interfaces[1]);
    zc::Vector<AssociatedTypeBindingData> markerBindings;
    expectRejected(
        TypeData(ExistentialTypeData{existentialInterface(interfaces[0]), zc::mv(noAdditional),
                                     zc::mv(duplicateMarkers), zc::mv(markerBindings)}),
        fixture, identity::IdentityInvariantKind::NonCanonicalEncoding);
  }

  zc::Vector<ExistentialInterfaceData> bindingAdditional;
  zc::Vector<identity::DefId> bindingMarkers;
  zc::Vector<AssociatedTypeBindingData> reversedBindings;
  reversedBindings.add(AssociatedTypeBindingData{associated[1], i32});
  reversedBindings.add(AssociatedTypeBindingData{associated[0], i32});
  expectRejected(
      TypeData(ExistentialTypeData{existentialInterface(interfaces[0]), zc::mv(bindingAdditional),
                                   zc::mv(bindingMarkers), zc::mv(reversedBindings)}),
      fixture, identity::IdentityInvariantKind::NonCanonicalEncoding);
}

ZC_TEST("SemanticTypeKey.RejectsForeignHandles") {
  StoreFixture local;
  StoreFixture foreign;
  const auto foreignType = foreign.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));
  expectRejected(TypeData(ReferenceTypeData{Mutability::Const, foreignType}), local,
                 identity::IdentityInvariantKind::ForeignContext);
  expectRejected(
      TypeData(InterfaceSelfTypeData{foreign.definition(identity::DefinitionKind::Interface)}),
      local, identity::IdentityInvariantKind::ForeignContext);
}

ZC_TEST("SemanticTypeKey.RejectsWrongDefinitionKindsAndUnknownGenericParameter") {
  StoreFixture fixture;
  const auto wrongNominal = fixture.definition(identity::DefinitionKind::AssociatedType);
  const auto wrongInterface = fixture.definition(identity::DefinitionKind::Class);
  const auto interface = fixture.definition(identity::DefinitionKind::Interface);
  const auto i32 = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));

  zc::Vector<identity::SemanticTypeId> noArguments;
  expectRejected(TypeData(NominalTypeData{wrongNominal, zc::mv(noArguments)}), fixture,
                 identity::IdentityInvariantKind::InvalidClosedValue);
  auto unknownParameter =
      identity::GenericParameterKey::fromBytes(zc::heapArray<uint8_t>(32, uint8_t{0xff}));
  ZC_REQUIRE(unknownParameter != zc::none);
  ZC_IF_SOME(value, unknownParameter) {
    expectRejected(TypeData(TypeParameterTypeData{zc::mv(value)}), fixture,
                   identity::IdentityInvariantKind::InvalidHandle);
  }
  zc::Vector<identity::SemanticTypeId> interfaceArguments;
  expectRejected(TypeData(InterfaceBoundTypeData{
                     InterfaceInstantiation{wrongInterface, zc::mv(interfaceArguments)}}),
                 fixture, identity::IdentityInvariantKind::InvalidClosedValue);
  expectRejected(TypeData(InterfaceSelfTypeData{wrongInterface}), fixture,
                 identity::IdentityInvariantKind::InvalidClosedValue);

  zc::Vector<ExistentialInterfaceData> additional;
  zc::Vector<identity::DefId> markers;
  zc::Vector<AssociatedTypeBindingData> bindings;
  bindings.add(AssociatedTypeBindingData{wrongInterface, i32});
  expectRejected(TypeData(ExistentialTypeData{existentialInterface(interface), zc::mv(additional),
                                              zc::mv(markers), zc::mv(bindings)}),
                 fixture, identity::IdentityInvariantKind::InvalidClosedValue);
}

ZC_TEST("SemanticTypeKey.AcceptsSharedAcyclicSubgraphs") {
  StoreFixture fixture;
  const auto child = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));
  const auto left = fixture.intern(TypeData(ReferenceTypeData{Mutability::Const, child}));
  const auto right = fixture.intern(TypeData(RawPointerTypeData{Mutability::Const, child}));
  auto admission =
      fixture.semanticTypes().canonicalizeClosed(TypeData(TupleTypeData{typeIds(left, right)}));
  ZC_EXPECT(admission.is<CanonicalTypeData>());
}

ZC_TEST("SemanticTypeKey.DeepSharedTupleKeysStaySmall") {
  StoreFixture first;
  StoreFixture second;
  second.intern(TypeData(PrimitiveTypeData{PrimitiveKind::Null}));
  auto left = first.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));
  auto right = second.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));
  ZC_REQUIRE(left != right);

  const auto start = zc::systemPreciseMonotonicClock().now();
  for (unsigned depth = 0; depth < 28; ++depth) {
    const auto parent = first.intern(TypeData(TupleTypeData{typeIds(left, left)}));
    ZC_EXPECT(parent == first.intern(TypeData(TupleTypeData{typeIds(left, left)})));
    left = parent;
    right = second.intern(TypeData(TupleTypeData{typeIds(right, right)}));
    const auto leftKey = keyFor(first, left).bytes();
    ZC_REQUIRE(leftKey.size() == 95);
    ZC_EXPECT(leftKey == keyFor(second, right).bytes());
  }
  ZC_EXPECT(zc::systemPreciseMonotonicClock().now() - start < 500 * zc::MILLISECONDS);
  ZC_EXPECT(first.semanticTypes().size() == 29);
}

ZC_TEST("SubstituteType.ReplacementArgumentsAreUsedSimultaneously") {
  StoreFixture fixture;
  const auto& t = fixture.parameter(0);
  const auto& u = fixture.parameter(1);
  const auto tType = fixture.intern(TypeData(TypeParameterTypeData{t.clone()}));
  const auto uType = fixture.intern(TypeData(TypeParameterTypeData{u.clone()}));
  const auto box = fixture.definition(identity::DefinitionKind::Class);
  zc::Vector<identity::SemanticTypeId> arguments;
  arguments.add(tType);
  const auto boxOfT = fixture.intern(TypeData(NominalTypeData{box, zc::mv(arguments)}));

  const TypeSubstitution self[] = {{t.clone(), tType}};
  const auto size = fixture.semanticTypes().size();
  ZC_EXPECT(substituted(fixture, tType, zc::arrayPtr(self)) == tType);
  ZC_EXPECT(substituted(fixture, boxOfT, zc::arrayPtr(self)) == boxOfT);
  ZC_EXPECT(fixture.semanticTypes().size() == size);

  const TypeSubstitution recursive[] = {{t.clone(), boxOfT}};
  ZC_EXPECT(substituted(fixture, tType, zc::arrayPtr(recursive)) == boxOfT);
  const TypeSubstitution swapped[] = {{t.clone(), uType}, {u.clone(), tType}};
  const auto pair = fixture.intern(TypeData(TupleTypeData{typeIds(tType, uType)}));
  const auto reversePair = fixture.intern(TypeData(TupleTypeData{typeIds(uType, tType)}));
  ZC_EXPECT(substituted(fixture, pair, zc::arrayPtr(swapped)) == reversePair);
}

ZC_TEST("SubstituteType.NormalizesUnionAndIntersectionMembers") {
  StoreFixture fixture;
  const auto& t = fixture.parameter(0);
  const auto& u = fixture.parameter(1);
  const auto tType = fixture.intern(TypeData(TypeParameterTypeData{t.clone()}));
  const auto uType = fixture.intern(TypeData(TypeParameterTypeData{u.clone()}));
  const auto i32 = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));
  const auto boolean = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::Bool}));
  const auto str = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::Str}));
  const auto any = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::Any}));
  const auto never = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::Never}));
  const auto unionWithI32 = fixture.intern(TypeData(UnionTypeData{typeIds(i32, tType)}));
  const auto intersectionWithI32 =
      fixture.intern(TypeData(IntersectionTypeData{typeIds(i32, tType)}));

  const TypeSubstitution toI32[] = {{t.clone(), i32}};
  const TypeSubstitution toAny[] = {{t.clone(), any}};
  const TypeSubstitution toNever[] = {{t.clone(), never}};
  ZC_EXPECT(substituted(fixture, unionWithI32, zc::arrayPtr(toI32)) == i32);
  ZC_EXPECT(substituted(fixture, unionWithI32, zc::arrayPtr(toAny)) == any);
  ZC_EXPECT(substituted(fixture, unionWithI32, zc::arrayPtr(toNever)) == i32);
  ZC_EXPECT(substituted(fixture, intersectionWithI32, zc::arrayPtr(toI32)) == i32);
  ZC_EXPECT(substituted(fixture, intersectionWithI32, zc::arrayPtr(toAny)) == i32);
  ZC_EXPECT(substituted(fixture, intersectionWithI32, zc::arrayPtr(toNever)) == never);

  const auto nestedUnion = fixture.intern(TypeData(UnionTypeData{typeIds(boolean, str)}));
  const auto nestedIntersection =
      fixture.intern(TypeData(IntersectionTypeData{typeIds(boolean, str)}));
  const TypeSubstitution unionMapping[] = {{t.clone(), nestedUnion}};
  const TypeSubstitution intersectionMapping[] = {{t.clone(), nestedIntersection}};
  auto unionMembers = typeIds(i32, boolean);
  unionMembers.add(str);
  auto intersectionMembers = typeIds(i32, boolean);
  intersectionMembers.add(str);
  const auto unionType = fixture.intern(TypeData(UnionTypeData{zc::mv(unionMembers)}));
  const auto intersectionType =
      fixture.intern(TypeData(IntersectionTypeData{zc::mv(intersectionMembers)}));
  ZC_EXPECT(substituted(fixture, unionWithI32, zc::arrayPtr(unionMapping)) == unionType);
  ZC_EXPECT(substituted(fixture, intersectionWithI32, zc::arrayPtr(intersectionMapping)) ==
            intersectionType);

  const auto tFirst =
      compareBytes(keyFor(fixture, tType).bytes(), keyFor(fixture, uType).bytes()) < 0;
  const auto first = tFirst ? tType : uType;
  const auto second = tFirst ? uType : tType;
  const auto parametric = fixture.intern(TypeData(UnionTypeData{typeIds(first, second)}));
  const TypeSubstitution reversed[] = {{t.clone(), tFirst ? str : i32},
                                       {u.clone(), tFirst ? i32 : str}};
  const auto sorted = fixture.intern(TypeData(UnionTypeData{typeIds(i32, str)}));
  ZC_EXPECT(substituted(fixture, parametric, zc::arrayPtr(reversed)) == sorted);
  const TypeSubstitution allNever[] = {{t.clone(), never}, {u.clone(), never}};
  ZC_EXPECT(substituted(fixture, parametric, zc::arrayPtr(allNever)) == never);
}

ZC_TEST("SubstituteType.ReordersAndDeduplicatesExistentialInterfaces") {
  StoreFixture fixture;
  const auto& t = fixture.parameter(0);
  const auto& u = fixture.parameter(1);
  const auto tType = fixture.intern(TypeData(TypeParameterTypeData{t.clone()}));
  const auto uType = fixture.intern(TypeData(TypeParameterTypeData{u.clone()}));
  const auto i32 = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::I32}));
  const auto str = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::Str}));
  const auto interface = fixture.definition(identity::DefinitionKind::Interface);
  const auto associated = fixture.definition(identity::DefinitionKind::AssociatedType);
  const auto instantiate = [&](identity::SemanticTypeId argument) {
    zc::Vector<identity::SemanticTypeId> arguments;
    arguments.add(argument);
    return ExistentialInterfaceData{interface, zc::mv(arguments)};
  };
  const auto tFirst = typeDigest(fixture, tType) < typeDigest(fixture, uType);
  zc::Vector<ExistentialInterfaceData> extra;
  extra.add(instantiate(tFirst ? tType : uType));
  extra.add(instantiate(tFirst ? uType : tType));
  zc::Vector<AssociatedTypeBindingData> bindings;
  bindings.add(AssociatedTypeBindingData{associated, tType});
  const auto parametric = fixture.intern(
      TypeData(ExistentialTypeData{instantiate(i32), zc::mv(extra), {}, zc::mv(bindings)}));

  const TypeSubstitution collapsed[] = {{t.clone(), i32}, {u.clone(), i32}};
  zc::Vector<AssociatedTypeBindingData> collapsedBindings;
  collapsedBindings.add(AssociatedTypeBindingData{associated, i32});
  const auto simple = fixture.intern(
      TypeData(ExistentialTypeData{instantiate(i32), {}, {}, zc::mv(collapsedBindings)}));
  ZC_EXPECT(substituted(fixture, parametric, zc::arrayPtr(collapsed)) == simple);

  const auto boolean = fixture.intern(TypeData(PrimitiveTypeData{PrimitiveKind::Bool}));
  const TypeSubstitution reordered[] = {{t.clone(), tFirst ? boolean : str},
                                        {u.clone(), tFirst ? str : boolean}};
  ZC_REQUIRE(typeDigest(fixture, str) < typeDigest(fixture, boolean));
  zc::Vector<ExistentialInterfaceData> sorted;
  sorted.add(instantiate(str));
  sorted.add(instantiate(boolean));
  zc::Vector<AssociatedTypeBindingData> sortedBindings;
  sortedBindings.add(AssociatedTypeBindingData{associated, tFirst ? boolean : str});
  const auto expected = fixture.intern(
      TypeData(ExistentialTypeData{instantiate(i32), zc::mv(sorted), {}, zc::mv(sortedBindings)}));
  ZC_EXPECT(substituted(fixture, parametric, zc::arrayPtr(reordered)) == expected);
}

}  // namespace zomlang::compiler::type::semantic
