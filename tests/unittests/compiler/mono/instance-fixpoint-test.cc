// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/mono/instance-fixpoint.h"

#include <cstdint>

#include "compiler/checker/inference/checked-facts.h"
#include "compiler/identity/brand.h"
#include "compiler/identity/canonical/identity-interner-set.h"
#include "compiler/identity/crypto/overload-header-digest.h"
#include "compiler/identity/key/definition-key.h"
#include "compiler/identity/source/source-snapshot.h"
#include "compiler/mir/built-mir.h"
#include "compiler/mono/instance-cloner.h"
#include "compiler/mono/instance-set.h"
#include "compiler/type/semantic-type-data.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/core/memory.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::mono {
namespace {

namespace tpsem = type::semantic;

using checker::checked::CanonicalSubstitutionId;
using checker::checked::FrozenSubstitutionStore;
using checker::checked::FrozenWitnessStore;
using checker::checked::SubstitutionData;
using checker::checked::WitnessArgumentsData;
using checker::checked::WitnessArgumentsId;
using checker::checked::WitnessEntry;
using checker::signature::CanonicalConstValue;
using checker::signature::CanonicalInteger;
using checker::signature::IntegerSign;
using identity::DefId;
using identity::GenericParameterIdentityRecord;
using identity::GenericParameterKey;
using identity::IdentityInternerSet;
using identity::RegistryBrandIssuer;
using identity::SemanticContextBrand;
using identity::SemanticContextFactory;
using identity::StableGenericParameterOwnerKey;
using ir::InstanceId;
using mir::MirBasicBlock;
using mir::MirBlockId;
using mir::MirBorrowKind;
using mir::MirCallableIdentity;
using mir::MirCallEffect;
using mir::MirFunction;
using mir::MirFunctionKind;
using mir::MirInitializationKind;
using mir::MirLocalDeclaration;
using mir::MirLocalId;
using mir::MirLocalKind;
using mir::MirOperand;
using mir::MirPlace;
using mir::MirProjection;
using mir::MirRvalue;
using mir::MirSourceScope;
using mir::MirSourceScopeId;
using mir::MirStatement;
using mir::MirTerminator;
using mir::MirUnsafeScopeBoundaryKind;
using type::SemanticTypeStore;

MirBlockId blockId(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(MirBlockId::fromOrdinal(ordinal));
}
MirLocalId localId(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(MirLocalId::fromOrdinal(ordinal));
}
MirSourceScopeId scopeId(uint32_t ordinal) {
  return ZC_REQUIRE_NONNULL(MirSourceScopeId::fromOrdinal(ordinal));
}

ir::CompactSpan span() { return {ir::SourceFileId::ModuleSource, 1, 7}; }

CanonicalConstValue integerConst(uint8_t value) {
  auto magnitude = zc::heapArray<uint8_t>(1, value);
  return CanonicalConstValue::integer(
      CanonicalInteger{IntegerSign::NonNegative, zc::mv(magnitude)});
}

MirPlace placeOf(MirLocalId local, identity::SemanticTypeId type) {
  return MirPlace(local, type, zc::Vector<MirProjection>(), type);
}

MirFunction functionWithBlocks(DefId owner, identity::SemanticTypeId resultType,
                               zc::Vector<MirBasicBlock>&& blocks) {
  zc::Vector<MirSourceScope> scopes;
  scopes.add(MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<MirLocalDeclaration> locals;
  locals.add(MirLocalDeclaration{localId(1), MirLocalKind::FunctionResult, resultType, scopeId(1),
                                 span()});
  return MirFunction{owner,
                     MirFunctionKind::Function,
                     identity::DefinitionKind::Function,
                     resultType,
                     span(),
                     zc::mv(scopes),
                     zc::mv(locals),
                     zc::mv(blocks)};
}

MirFunction voidFunction(DefId owner, identity::SemanticTypeId resultType) {
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(MirBasicBlock{blockId(1), scopeId(1), zc::Vector<MirStatement>(),
                           MirTerminator::returnVoid(span())});
  return functionWithBlocks(owner, resultType, zc::mv(blocks));
}

MirTerminator callTerminator(MirCallableIdentity&& callee, identity::SemanticTypeId scalar,
                             MirLocalId destination, MirBlockId normalTarget) {
  zc::Vector<MirOperand> arguments;
  arguments.add(MirOperand::constant(scalar, integerConst(42)));
  zc::Maybe<mir::MirBlockId> unwind;
  return MirTerminator::call(zc::mv(callee), zc::mv(arguments), MirCallEffect::noActivation(),
                             placeOf(destination, scalar), normalTarget, zc::mv(unwind), span());
}

/// \brief Owns one semantic context with branded definitions and the canonical
/// type store the fixpoint interns substituted grounds into.
class MonoCoreFixture final {
public:
  MonoCoreFixture() {
    auto issuedContext = factory.issue();
    ZC_REQUIRE(issuedContext != zc::none);
    context = ZC_ASSERT_NONNULL(issuedContext);
    auto issuedInterners = IdentityInternerSet::create(factory, context);
    ZC_REQUIRE(issuedInterners != zc::none);
    interners = zc::heap<IdentityInternerSet>(zc::mv(ZC_ASSERT_NONNULL(issuedInterners)));
    auto issuedBrandIssuer = factory.issueRegistryBrandIssuer(context);
    ZC_REQUIRE(issuedBrandIssuer != zc::none);
    brandIssuer = zc::mv(ZC_ASSERT_NONNULL(issuedBrandIssuer));
    auto issuedToken = factory.issueSemanticTypeStoreConstructionToken(context);
    ZC_REQUIRE(issuedToken != zc::none);
    semanticTypes = zc::heap<SemanticTypeStore>(zc::mv(ZC_ASSERT_NONNULL(issuedToken)), *interners);
  }

  SemanticContextBrand brand() const noexcept { return context; }
  SemanticTypeStore& store() noexcept { return *semanticTypes; }

  DefId functionDefinition(zc::StringPtr name) {
    auto declared = identity::DeclaredDefinitionName::fromCanonical(name);
    ZC_REQUIRE(declared != zc::none);
    zc::Vector<identity::EnclosingStableOwnerKey> owners;
    auto overloadBytes = zc::heapArray<uint8_t>(32, static_cast<uint8_t>(name.size()));
    auto overloadDigest = identity::OverloadHeaderDigest::fromBytes(overloadBytes.asPtr());
    ZC_REQUIRE(overloadDigest != zc::none);
    zc::Maybe<identity::OverloadHeaderDigest> overload = zc::mv(ZC_ASSERT_NONNULL(overloadDigest));
    auto record = identity::DefinitionIdentityRecord::from(
        tests::test_identity_detail::module(), zc::mv(owners), identity::DefinitionKind::Function,
        identity::DefinitionNamespace::Value, zc::mv(ZC_ASSERT_NONNULL(declared)),
        zc::mv(overload));
    ZC_REQUIRE(record != zc::none);
    auto key = identity::DefinitionKey::compute(ZC_ASSERT_NONNULL(record));
    auto admitted = interners->internDefinition(context, key, ZC_ASSERT_NONNULL(record));
    ZC_REQUIRE(admitted.is<DefId>());
    return admitted.get<DefId>();
  }

  DefId structDefinition(zc::StringPtr name) {
    auto declared = identity::DeclaredDefinitionName::fromCanonical(name);
    ZC_REQUIRE(declared != zc::none);
    zc::Vector<identity::EnclosingStableOwnerKey> owners;
    zc::Maybe<identity::OverloadHeaderDigest> noOverload;
    auto record = identity::DefinitionIdentityRecord::from(
        tests::test_identity_detail::module(), zc::mv(owners), identity::DefinitionKind::Struct,
        identity::DefinitionNamespace::Type, zc::mv(ZC_ASSERT_NONNULL(declared)),
        zc::mv(noOverload));
    ZC_REQUIRE(record != zc::none);
    auto key = identity::DefinitionKey::compute(ZC_ASSERT_NONNULL(record));
    auto admitted = interners->internDefinition(context, key, ZC_ASSERT_NONNULL(record));
    ZC_REQUIRE(admitted.is<DefId>());
    return admitted.get<DefId>();
  }

  GenericParameterKey genericKey(DefId owner, uint32_t ordinal) {
    auto entry = interners->definition(owner);
    ZC_REQUIRE(entry != zc::none);
    auto stableOwner =
        StableGenericParameterOwnerKey::definition(ZC_ASSERT_NONNULL(entry).key().clone());
    auto record = GenericParameterIdentityRecord::type(zc::mv(stableOwner), ordinal);
    auto key = GenericParameterKey::compute(record);
    auto admitted = interners->internGenericParameter(context, key, record);
    ZC_REQUIRE(admitted.is<identity::GenericParameterId>());
    return key;
  }

  identity::SemanticTypeId primitive(tpsem::PrimitiveKind kind) {
    auto canonical =
        semanticTypes->canonicalizeClosed(tpsem::TypeData(tpsem::PrimitiveTypeData{kind}));
    ZC_REQUIRE(canonical.is<tpsem::CanonicalTypeData>());
    auto interned = semanticTypes->intern(zc::mv(canonical).get<tpsem::CanonicalTypeData>());
    ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
    return interned.get<type::SemanticTypeInterned>().id;
  }

  identity::SemanticTypeId typeParameter(const GenericParameterKey& key) {
    auto canonical = semanticTypes->canonicalizeClosed(
        tpsem::TypeData(tpsem::TypeParameterTypeData{key.clone()}));
    ZC_REQUIRE(canonical.is<tpsem::CanonicalTypeData>());
    auto interned = semanticTypes->intern(zc::mv(canonical).get<tpsem::CanonicalTypeData>());
    ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
    return interned.get<type::SemanticTypeInterned>().id;
  }

  identity::SemanticTypeId rawPointer(tpsem::Mutability mutability,
                                      identity::SemanticTypeId pointee) {
    auto canonical = semanticTypes->canonicalizeClosed(
        tpsem::TypeData(tpsem::RawPointerTypeData{mutability, pointee}));
    ZC_REQUIRE(canonical.is<tpsem::CanonicalTypeData>());
    auto interned = semanticTypes->intern(zc::mv(canonical).get<tpsem::CanonicalTypeData>());
    ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
    return interned.get<type::SemanticTypeInterned>().id;
  }

  void freezeStores(zc::Vector<FrozenSubstitutionStore::Record>&& substitutionRecords,
                    zc::Vector<FrozenWitnessStore::Record>&& witnessRecords) {
    auto substitutionBrand = ZC_ASSERT_NONNULL(brandIssuer).issue();
    auto witnessBrand = ZC_ASSERT_NONNULL(brandIssuer).issue();
    ZC_REQUIRE(substitutionBrand != zc::none && witnessBrand != zc::none);
    auto substitutions = FrozenSubstitutionStore::from(
        context, ZC_ASSERT_NONNULL(substitutionBrand), zc::mv(substitutionRecords));
    auto witnesses =
        FrozenWitnessStore::from(context, ZC_ASSERT_NONNULL(witnessBrand), zc::mv(witnessRecords));
    ZC_REQUIRE(substitutions != zc::none && witnesses != zc::none);
    substitutionStore = zc::mv(ZC_ASSERT_NONNULL(substitutions));
    witnessStore = zc::mv(ZC_ASSERT_NONNULL(witnesses));
  }

  CanonicalSubstitutionId substitutionId(uint32_t index) {
    return ZC_ASSERT_NONNULL(ZC_ASSERT_NONNULL(substitutionStore).idAt(index));
  }
  WitnessArgumentsId witnessId(uint32_t index) {
    return ZC_ASSERT_NONNULL(ZC_ASSERT_NONNULL(witnessStore).idAt(index));
  }

  InstanceId instance(DefId definition, CanonicalSubstitutionId substitution,
                      WitnessArgumentsId witness) {
    return ZC_ASSERT_NONNULL(ir::InstanceId::from(context, definition, substitution, witness));
  }

  zc::Array<uint8_t> definitionKey(DefId definition) {
    auto entry = interners->definition(definition);
    ZC_REQUIRE(entry != zc::none);
    return ZC_ASSERT_NONNULL(entry).key().encode();
  }

private:
  SemanticContextFactory factory;
  SemanticContextBrand context;
  zc::Own<IdentityInternerSet> interners;
  zc::Maybe<RegistryBrandIssuer> brandIssuer;
  zc::Own<SemanticTypeStore> semanticTypes;
  zc::Maybe<FrozenSubstitutionStore> substitutionStore;
  zc::Maybe<FrozenWitnessStore> witnessStore;
};

struct TemplateEntry final {
  DefId definition;
  zc::Own<MirFunction> function;
  zc::Vector<GenericParameterKey> keys;
};

struct LiveSubstitution final {
  CanonicalSubstitutionId id;
  SubstitutionData data;
  zc::Array<uint8_t> bytes;
};

struct LiveWitness final {
  WitnessArgumentsId id;
  zc::Array<uint8_t> bytes;
};

/// \brief Hand-driven evidence provider: templates, keys, and records are
/// installed by the component test instead of a session repository.
class FakeProvider final : public MonoEvidenceProvider {
public:
  explicit FakeProvider(MonoCoreFixture& fixture) : fixture(fixture) {}

  void setTemplate(DefId definition, MirFunction&& function,
                   zc::Vector<GenericParameterKey>&& keys) {
    templates.add(TemplateEntry{definition, zc::heap<MirFunction>(zc::mv(function)), zc::mv(keys)});
  }

  void addSubstitution(GenericParameterKey parameter, identity::SemanticTypeId argument) {
    zc::Vector<GenericParameterKey> parameters;
    parameters.add(zc::mv(parameter));
    zc::Vector<identity::SemanticTypeId> arguments;
    arguments.add(argument);
    auto bytes =
        zc::heapArray<uint8_t>(1, static_cast<uint8_t>(0xa0 + pendingSubstitutions.size()));
    pendingSubstitutions.add(PendingSubstitution{
        SubstitutionData{zc::mv(parameters), zc::mv(arguments)}, zc::mv(bytes)});
  }

  void addEmptyWitness() {
    auto bytes = zc::heapArray<uint8_t>(1, static_cast<uint8_t>(0xb0 + pendingWitnesses.size()));
    pendingWitnesses.add(zc::mv(bytes));
  }

  /// \brief Freezes the fixture stores and binds issued ids to pending records.
  void freeze() {
    zc::Vector<FrozenSubstitutionStore::Record> substitutionRecords;
    zc::Vector<FrozenWitnessStore::Record> witnessRecords;
    for (const auto& pending : pendingSubstitutions) {
      zc::Vector<GenericParameterKey> parameters;
      for (const auto& parameter : pending.data.parameters) { parameters.add(parameter.clone()); }
      zc::Vector<identity::SemanticTypeId> arguments;
      for (const auto argument : pending.data.arguments) { arguments.add(argument); }
      substitutionRecords.add(
          FrozenSubstitutionStore::Record{SubstitutionData{zc::mv(parameters), zc::mv(arguments)},
                                          zc::heapArray(pending.bytes.asPtr())});
    }
    for (const auto& pending : pendingWitnesses) {
      witnessRecords.add(FrozenWitnessStore::Record{
          WitnessArgumentsData{zc::Vector<WitnessEntry>()}, zc::heapArray(pending.asPtr())});
    }
    fixture.freezeStores(zc::mv(substitutionRecords), zc::mv(witnessRecords));
    for (uint32_t index = 0; index < pendingSubstitutions.size(); ++index) {
      liveSubstitutions.add(LiveSubstitution{fixture.substitutionId(index),
                                             zc::mv(pendingSubstitutions[index].data),
                                             zc::mv(pendingSubstitutions[index].bytes)});
    }
    for (uint32_t index = 0; index < pendingWitnesses.size(); ++index) {
      liveWitnesses.add(LiveWitness{fixture.witnessId(index), zc::mv(pendingWitnesses[index])});
    }
    pendingSubstitutions.clear();
    pendingWitnesses.clear();
  }

  CanonicalSubstitutionId substitutionAt(uint32_t index) const {
    return liveSubstitutions[index].id;
  }
  WitnessArgumentsId witnessAt(uint32_t index) const { return liveWitnesses[index].id; }

  zc::Maybe<const MirFunction&> templateFor(DefId definition) const override {
    ZC_IF_SOME(index, indexOf(definition)) { return *templates[index].function; }
    return zc::none;
  }

  zc::Maybe<zc::Vector<GenericParameterKey>> genericParameterKeys(DefId definition) const override {
    ZC_IF_SOME(index, indexOf(definition)) {
      zc::Vector<GenericParameterKey> keys;
      for (const auto& key : templates[index].keys) { keys.add(key.clone()); }
      return zc::mv(keys);
    }
    return zc::none;
  }

  zc::Maybe<const SubstitutionData&> substitution(CanonicalSubstitutionId id) const override {
    for (const auto& live : liveSubstitutions) {
      if (live.id == id) { return live.data; }
    }
    return zc::none;
  }
  zc::Maybe<zc::ArrayPtr<const uint8_t>> substitutionRecord(
      CanonicalSubstitutionId id) const override {
    for (const auto& live : liveSubstitutions) {
      if (live.id == id) { return live.bytes.asPtr(); }
    }
    return zc::none;
  }
  zc::Maybe<zc::ArrayPtr<const uint8_t>> witnessRecord(WitnessArgumentsId id) const override {
    for (const auto& live : liveWitnesses) {
      if (live.id == id) { return live.bytes.asPtr(); }
    }
    return zc::none;
  }
  zc::Maybe<zc::Array<uint8_t>> definitionKey(DefId definition) const override {
    return fixture.definitionKey(definition);
  }

private:
  struct PendingSubstitution final {
    SubstitutionData data;
    zc::Array<uint8_t> bytes;
  };

  zc::Maybe<size_t> indexOf(DefId definition) const {
    for (size_t index = 0; index < templates.size(); ++index) {
      if (templates[index].definition == definition) { return index; }
    }
    return zc::none;
  }

  MonoCoreFixture& fixture;
  zc::Vector<TemplateEntry> templates;
  zc::Vector<PendingSubstitution> pendingSubstitutions;
  zc::Vector<zc::Array<uint8_t>> pendingWitnesses;
  zc::Vector<LiveSubstitution> liveSubstitutions;
  zc::Vector<LiveWitness> liveWitnesses;
};

/// \brief One root whose single block ends in one Instance call then returns.
MirFunction callingRoot(DefId root, identity::SemanticTypeId scalar, MirCallableIdentity&& callee) {
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(MirBasicBlock{blockId(1), scopeId(1), zc::Vector<MirStatement>(),
                           callTerminator(callee.clone(), scalar, localId(1), blockId(2))});
  blocks.add(MirBasicBlock{blockId(2), scopeId(1), zc::Vector<MirStatement>(),
                           MirTerminator::returnVoid(span())});
  return functionWithBlocks(root, scalar, zc::mv(blocks));
}

/// \brief Root issuing two Instance calls before returning.
MirFunction twoCallRoot(DefId root, identity::SemanticTypeId scalar, MirCallableIdentity&& first,
                        MirCallableIdentity&& second) {
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(MirBasicBlock{blockId(1), scopeId(1), zc::Vector<MirStatement>(),
                           callTerminator(first.clone(), scalar, localId(1), blockId(2))});
  blocks.add(MirBasicBlock{blockId(2), scopeId(1), zc::Vector<MirStatement>(),
                           callTerminator(second.clone(), scalar, localId(1), blockId(3))});
  blocks.add(MirBasicBlock{blockId(3), scopeId(1), zc::Vector<MirStatement>(),
                           MirTerminator::returnVoid(span())});
  return functionWithBlocks(root, scalar, zc::mv(blocks));
}

constexpr uint64_t kTestInstanceBudget = mono::kMonomorphizationInstanceBudget;
constexpr uint64_t kTestNodeBudget = mono::kMonomorphizationSubstitutionNodeBudget;

}  // namespace

ZC_TEST("MonoFixpoint.sharesOneInstanceForRepeatedSameSubstitutionCalls") {
  MonoCoreFixture fixture;
  FakeProvider provider(fixture);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto rootDef = fixture.functionDefinition("entry"_zc);
  const auto genericDef = fixture.functionDefinition("identity"_zc);
  const auto key = fixture.genericKey(genericDef, 0);
  const auto parameter = fixture.typeParameter(key);
  provider.setTemplate(genericDef, voidFunction(genericDef, parameter), [&] {
    zc::Vector<GenericParameterKey> keys;
    keys.add(key.clone());
    return keys;
  }());
  provider.addSubstitution(key.clone(), i32);
  provider.addEmptyWitness();
  provider.freeze();
  const auto instance =
      fixture.instance(genericDef, provider.substitutionAt(0), provider.witnessAt(0));
  auto root = callingRoot(rootDef, i32, MirCallableIdentity::instance(instance));
  zc::Vector<const MirFunction*> roots;
  roots.add(&root);

  auto result = collectInstances(roots.asPtr(), provider, fixture.store(), kTestInstanceBudget,
                                 kTestNodeBudget);
  ZC_REQUIRE(result.is<zc::Vector<MonoRawInstance>>());
  const auto& instances = result.get<zc::Vector<MonoRawInstance>>();
  ZC_EXPECT(instances.size() == 1);
  ZC_EXPECT(instances[0].identity == instance);
  // The substituted template body closes over i32, not the type parameter.
  ZC_EXPECT(instances[0].body.resultType == i32);
}

ZC_TEST("MonoFixpoint.producesTwoSortedInstancesForDistinctSubstitutions") {
  MonoCoreFixture fixture;
  FakeProvider provider(fixture);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto boolean = fixture.primitive(tpsem::PrimitiveKind::Bool);
  const auto rootDef = fixture.functionDefinition("entry"_zc);
  const auto genericDef = fixture.functionDefinition("identity"_zc);
  const auto key = fixture.genericKey(genericDef, 0);
  const auto parameter = fixture.typeParameter(key);
  provider.setTemplate(genericDef, voidFunction(genericDef, parameter), [&] {
    zc::Vector<GenericParameterKey> keys;
    keys.add(key.clone());
    return keys;
  }());
  provider.addSubstitution(key.clone(), i32);
  provider.addSubstitution(key.clone(), boolean);
  provider.addEmptyWitness();
  provider.freeze();
  const auto i32Instance =
      fixture.instance(genericDef, provider.substitutionAt(0), provider.witnessAt(0));
  const auto boolInstance =
      fixture.instance(genericDef, provider.substitutionAt(1), provider.witnessAt(0));
  auto root = twoCallRoot(rootDef, i32, MirCallableIdentity::instance(i32Instance),
                          MirCallableIdentity::instance(boolInstance));
  zc::Vector<const MirFunction*> roots;
  roots.add(&root);

  auto result = collectInstances(roots.asPtr(), provider, fixture.store(), kTestInstanceBudget,
                                 kTestNodeBudget);
  ZC_REQUIRE(result.is<zc::Vector<MonoRawInstance>>());
  auto instances = zc::mv(result.get<zc::Vector<MonoRawInstance>>());
  ZC_REQUIRE(instances.size() == 2);
  sortInstancesByIdentity(instances);
  ZC_EXPECT(instancesAreFrameSorted(instances.asPtr()));
  ZC_EXPECT(instances[0].identity != instances[1].identity);
}

ZC_TEST("MonoFixpoint.rejectsRecursiveInstantiationChainWithZom6010Shape") {
  MonoCoreFixture fixture;
  FakeProvider provider(fixture);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto boolean = fixture.primitive(tpsem::PrimitiveKind::Bool);
  const auto rootDef = fixture.functionDefinition("entry"_zc);
  const auto genericDef = fixture.functionDefinition("recursive"_zc);
  const auto key = fixture.genericKey(genericDef, 0);
  const auto parameter = fixture.typeParameter(key);
  // The generic template itself issues a nested instantiation of the same head.
  provider.addSubstitution(key.clone(), i32);
  provider.addSubstitution(key.clone(), boolean);
  provider.addEmptyWitness();
  provider.freeze();
  const auto i32Instance =
      fixture.instance(genericDef, provider.substitutionAt(0), provider.witnessAt(0));
  const auto boolInstance =
      fixture.instance(genericDef, provider.substitutionAt(1), provider.witnessAt(0));
  auto nestedRoot = callingRoot(genericDef, parameter, MirCallableIdentity::instance(boolInstance));
  provider.setTemplate(genericDef, zc::mv(nestedRoot), [&] {
    zc::Vector<GenericParameterKey> keys;
    keys.add(key.clone());
    return keys;
  }());
  auto root = callingRoot(rootDef, i32, MirCallableIdentity::instance(i32Instance));
  zc::Vector<const MirFunction*> roots;
  roots.add(&root);

  auto result = collectInstances(roots.asPtr(), provider, fixture.store(), kTestInstanceBudget,
                                 kTestNodeBudget);
  ZC_REQUIRE(result.is<MonoCycleError>());
  const auto& cycle = result.get<MonoCycleError>();
  ZC_EXPECT(cycle.root == i32Instance);
  ZC_REQUIRE(cycle.chain.size() == 2);
  ZC_EXPECT(cycle.chain[1] == boolInstance);
}

ZC_TEST("MonoFixpoint.rejectsInstanceCountBudgetExceedanceWithZom6011Shape") {
  MonoCoreFixture fixture;
  FakeProvider provider(fixture);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto rootDef = fixture.functionDefinition("entry"_zc);
  const auto genericDef = fixture.functionDefinition("identity"_zc);
  const auto key = fixture.genericKey(genericDef, 0);
  const auto parameter = fixture.typeParameter(key);
  provider.setTemplate(genericDef, voidFunction(genericDef, parameter), [&] {
    zc::Vector<GenericParameterKey> keys;
    keys.add(key.clone());
    return keys;
  }());
  provider.addSubstitution(key.clone(), i32);
  provider.addEmptyWitness();
  provider.freeze();
  const auto instance =
      fixture.instance(genericDef, provider.substitutionAt(0), provider.witnessAt(0));
  auto root = callingRoot(rootDef, i32, MirCallableIdentity::instance(instance));
  zc::Vector<const MirFunction*> roots;
  roots.add(&root);

  auto result = collectInstances(roots.asPtr(), provider, fixture.store(), 0, kTestNodeBudget);
  ZC_REQUIRE(result.is<MonoBudgetError>());
  const auto& budget = result.get<MonoBudgetError>();
  ZC_EXPECT(budget.requestedInstanceCount == 1);
  ZC_EXPECT(budget.instanceLimit == 0);
  ZC_EXPECT(budget.root == instance);
}

ZC_TEST("MonoFixpoint.reportsUnresolvedEdgeWhenTemplateIsMissing") {
  MonoCoreFixture fixture;
  FakeProvider provider(fixture);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto rootDef = fixture.functionDefinition("entry"_zc);
  const auto genericDef = fixture.functionDefinition("ghost"_zc);
  const auto key = fixture.genericKey(genericDef, 0);
  provider.addSubstitution(key.clone(), i32);
  provider.addEmptyWitness();
  provider.freeze();
  const auto instance =
      fixture.instance(genericDef, provider.substitutionAt(0), provider.witnessAt(0));
  auto root = callingRoot(rootDef, i32, MirCallableIdentity::instance(instance));
  zc::Vector<const MirFunction*> roots;
  roots.add(&root);

  auto result = collectInstances(roots.asPtr(), provider, fixture.store(), kTestInstanceBudget,
                                 kTestNodeBudget);
  ZC_EXPECT(result.is<MonoUnresolvedEdgeError>());
}

ZC_TEST("MonoInstanceBody.rejectsResidualGenericParameterKey") {
  MonoCoreFixture fixture;
  const auto genericDef = fixture.functionDefinition("identity"_zc);
  const auto key = fixture.genericKey(genericDef, 0);
  const auto parameter = fixture.typeParameter(key);
  auto body = voidFunction(genericDef, parameter);
  zc::Vector<GenericParameterKey> keys;
  keys.add(key.clone());

  const identity::SemanticTypeId arguments[] = {fixture.primitive(tpsem::PrimitiveKind::I32)};
  auto rejection =
      validateInstanceBody(body, keys.asPtr(), zc::arrayPtr(arguments), fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoBodyRejectionKind::ResidualGenericKey);
  // With the callee key removed from the residual set, the same slot is simply a
  // non-scalar carrier.
  zc::Vector<GenericParameterKey> noKeys;
  auto carrier = validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store());
  ZC_REQUIRE(carrier != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(carrier).kind == MonoBodyRejectionKind::NonScalarCarrier);
}

ZC_TEST("MonoInstanceBody.acceptsUnusedScalarArgumentsWithUnitResult") {
  MonoCoreFixture fixture;
  const auto genericDef = fixture.functionDefinition("empty"_zc);
  const auto body = voidFunction(genericDef, fixture.primitive(tpsem::PrimitiveKind::Unit));
  const GenericParameterKey keys[] = {fixture.genericKey(genericDef, 0),
                                      fixture.genericKey(genericDef, 1),
                                      fixture.genericKey(genericDef, 2)};
  const identity::SemanticTypeId arguments[] = {fixture.primitive(tpsem::PrimitiveKind::I32),
                                                fixture.primitive(tpsem::PrimitiveKind::I64),
                                                fixture.primitive(tpsem::PrimitiveKind::Bool)};
  ZC_EXPECT(validateInstanceBody(body, zc::arrayPtr(keys), zc::arrayPtr(arguments),
                                 fixture.store()) == zc::none);
}

ZC_TEST("MonoInstanceBody.rejectsUnsupportedUnusedArgumentAfterAdmittedArgument") {
  MonoCoreFixture fixture;
  const auto genericDef = fixture.functionDefinition("empty"_zc);
  const auto unit = fixture.primitive(tpsem::PrimitiveKind::Unit);
  const auto body = voidFunction(genericDef, unit);
  const GenericParameterKey keys[] = {fixture.genericKey(genericDef, 0),
                                      fixture.genericKey(genericDef, 1)};
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto expectRejection = [&](identity::SemanticTypeId unused, MonoBodyRejectionKind kind) {
    const identity::SemanticTypeId arguments[] = {i32, unused};
    const auto rejection =
        validateInstanceBody(body, zc::arrayPtr(keys), zc::arrayPtr(arguments), fixture.store());
    ZC_REQUIRE(rejection != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == kind);
    ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).blockOrdinal == 0);
    ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).statementOrdinal == 0);
  };
  expectRejection(fixture.primitive(tpsem::PrimitiveKind::U8),
                  MonoBodyRejectionKind::NonScalarCarrier);
  expectRejection(unit, MonoBodyRejectionKind::NonScalarCarrier);
  expectRejection(fixture.rawPointer(tpsem::Mutability::Const, i32),
                  MonoBodyRejectionKind::ReferenceCarrier);
  expectRejection(fixture.typeParameter(keys[1]), MonoBodyRejectionKind::ResidualGenericKey);
}

ZC_TEST("MonoInstanceBody.rejectsNonScalarCarrierType") {
  MonoCoreFixture fixture;
  const auto u8 = fixture.primitive(tpsem::PrimitiveKind::U8);
  const auto genericDef = fixture.functionDefinition("take_u8"_zc);
  auto body = voidFunction(genericDef, u8);
  zc::Vector<GenericParameterKey> noKeys;

  auto rejection = validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoBodyRejectionKind::NonScalarCarrier);
}

ZC_TEST("MonoInstanceBody.rejectsReferenceCarrierType") {
  MonoCoreFixture fixture;
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  auto canonical = fixture.store().canonicalizeClosed(
      tpsem::TypeData(tpsem::ReferenceTypeData{tpsem::Mutability::Const, i32}));
  ZC_REQUIRE(canonical.is<tpsem::CanonicalTypeData>());
  auto interned = fixture.store().intern(zc::mv(canonical).get<tpsem::CanonicalTypeData>());
  ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
  const auto reference = interned.get<type::SemanticTypeInterned>().id;
  const auto genericDef = fixture.functionDefinition("ref_identity"_zc);
  auto body = voidFunction(genericDef, reference);
  zc::Vector<GenericParameterKey> noKeys;

  auto rejection = validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoBodyRejectionKind::ReferenceCarrier);
}

namespace {

/// \brief Interns a closed nominal type whose definition is \p definition.
identity::SemanticTypeId closedNominal(MonoCoreFixture& fixture, DefId definition) {
  auto canonical = fixture.store().canonicalizeClosed(
      tpsem::TypeData(tpsem::NominalTypeData{definition, zc::Vector<identity::SemanticTypeId>{}}));
  ZC_REQUIRE(canonical.is<tpsem::CanonicalTypeData>());
  auto interned = fixture.store().intern(zc::mv(canonical).get<tpsem::CanonicalTypeData>());
  ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
  return interned.get<type::SemanticTypeInterned>().id;
}

identity::SemanticTypeId referenceTo(MonoCoreFixture& fixture, tpsem::Mutability mutability,
                                     identity::SemanticTypeId referent) {
  auto canonical = fixture.store().canonicalizeClosed(
      tpsem::TypeData(tpsem::ReferenceTypeData{mutability, referent}));
  ZC_REQUIRE(canonical.is<tpsem::CanonicalTypeData>());
  auto interned = fixture.store().intern(zc::mv(canonical).get<tpsem::CanonicalTypeData>());
  ZC_REQUIRE(interned.is<type::SemanticTypeInterned>());
  return interned.get<type::SemanticTypeInterned>().id;
}

/// \brief Builds a scalar-result function whose first parameter is a receiver
/// local of \p receiverType.
MirFunction receiverFunction(DefId owner, identity::SemanticTypeId resultType,
                             identity::SemanticTypeId receiverType) {
  zc::Vector<MirSourceScope> scopes;
  scopes.add(MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<MirLocalDeclaration> locals;
  locals.add(
      MirLocalDeclaration{localId(1), MirLocalKind::Parameter, receiverType, scopeId(1), span()});
  locals.add(MirLocalDeclaration{localId(2), MirLocalKind::FunctionResult, resultType, scopeId(1),
                                 span()});
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(MirBasicBlock{blockId(1), scopeId(1), zc::Vector<MirStatement>(),
                           MirTerminator::returnVoid(span())});
  return MirFunction{owner,
                     MirFunctionKind::Function,
                     identity::DefinitionKind::Method,
                     resultType,
                     span(),
                     zc::mv(scopes),
                     zc::mv(locals),
                     zc::mv(blocks)};
}

/// \brief Builds a method body with an explicit local declaration list.
MirFunction functionWithLocals(DefId owner, identity::SemanticTypeId resultType,
                               zc::Vector<MirLocalDeclaration> locals) {
  zc::Vector<MirSourceScope> scopes;
  scopes.add(MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(MirBasicBlock{blockId(1), scopeId(1), zc::Vector<MirStatement>(),
                           MirTerminator::returnVoid(span())});
  return MirFunction{owner,
                     MirFunctionKind::Function,
                     identity::DefinitionKind::Method,
                     resultType,
                     span(),
                     zc::mv(scopes),
                     zc::mv(locals),
                     zc::mv(blocks)};
}

MirLocalDeclaration localDecl(uint32_t ordinal, MirLocalKind kind, identity::SemanticTypeId type) {
  return MirLocalDeclaration{localId(ordinal), kind, type, scopeId(1), span()};
}

}  // namespace

ZC_TEST("MonoInstanceBody.admitsClosedConcreteNominalReceiverReference") {
  MonoCoreFixture fixture;
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto dog = closedNominal(fixture, fixture.structDefinition("Dog"_zc));
  const auto sharedReceiver = referenceTo(fixture, tpsem::Mutability::Const, dog);
  const auto mutableReceiver = referenceTo(fixture, tpsem::Mutability::Mutable, dog);
  const auto method = fixture.functionDefinition("dog_echo"_zc);
  zc::Vector<GenericParameterKey> noKeys;

  auto sharedBody = receiverFunction(method, i32, sharedReceiver);
  ZC_EXPECT(validateInstanceBody(sharedBody, noKeys.asPtr(), {}, fixture.store()) == zc::none);

  auto mutableBody = receiverFunction(method, i32, mutableReceiver);
  ZC_EXPECT(validateInstanceBody(mutableBody, noKeys.asPtr(), {}, fixture.store()) == zc::none);
}

ZC_TEST("MonoInstanceBody.rejectsGenericTypeParameterReceiverReference") {
  MonoCoreFixture fixture;
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto method = fixture.functionDefinition("generic_method"_zc);
  const GenericParameterKey keys[] = {fixture.genericKey(method, 0)};
  const auto typeParameter = fixture.typeParameter(keys[0]);
  const auto genericReceiver = referenceTo(fixture, tpsem::Mutability::Const, typeParameter);
  auto body = receiverFunction(method, i32, genericReceiver);

  auto rejection = validateInstanceBody(body, zc::arrayPtr(keys), {}, fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoBodyRejectionKind::ReferenceCarrier);
}

// The receiver nominal/reference must not be admitted in type arguments: the
// type-argument loop is independent of the receiver slot and stays scalar.
ZC_TEST("MonoInstanceBody.rejectsReceiverNominalInTypeArguments") {
  MonoCoreFixture fixture;
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto dog = closedNominal(fixture, fixture.structDefinition("Dog"_zc));
  const auto receiver = referenceTo(fixture, tpsem::Mutability::Const, dog);
  const auto method = fixture.functionDefinition("dog_method"_zc);
  auto body = receiverFunction(method, i32, receiver);
  zc::Vector<GenericParameterKey> noKeys;
  const identity::SemanticTypeId typeArguments[] = {dog};

  auto rejection =
      validateInstanceBody(body, noKeys.asPtr(), zc::arrayPtr(typeArguments), fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoBodyRejectionKind::NonScalarCarrier);
}

// A nominal result type is not a receiver projection slot and stays rejected.
ZC_TEST("MonoInstanceBody.rejectsReceiverNominalResultType") {
  MonoCoreFixture fixture;
  const auto dog = closedNominal(fixture, fixture.structDefinition("Dog"_zc));
  const auto receiver = referenceTo(fixture, tpsem::Mutability::Const, dog);
  const auto method = fixture.functionDefinition("dog_method"_zc);
  auto body = receiverFunction(method, dog, receiver);
  zc::Vector<GenericParameterKey> noKeys;

  auto rejection = validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoBodyRejectionKind::NonScalarCarrier);
}

// A second parameter that names the same closed receiver reference is not the
// receiver slot and must stay a ReferenceCarrier.
ZC_TEST("MonoInstanceBody.rejectsReceiverReferenceInSecondParameter") {
  MonoCoreFixture fixture;
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto dog = closedNominal(fixture, fixture.structDefinition("Dog"_zc));
  const auto receiver = referenceTo(fixture, tpsem::Mutability::Const, dog);
  const auto method = fixture.functionDefinition("dog_method"_zc);
  zc::Vector<MirLocalDeclaration> locals;
  locals.add(localDecl(1, MirLocalKind::Parameter, receiver));
  locals.add(localDecl(2, MirLocalKind::Parameter, receiver));
  locals.add(localDecl(3, MirLocalKind::FunctionResult, i32));
  auto body = functionWithLocals(method, i32, zc::mv(locals));
  zc::Vector<GenericParameterKey> noKeys;

  auto rejection = validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoBodyRejectionKind::ReferenceCarrier);
}

// A UserLocal holding the receiver nominal is not a projection slot and must
// stay a NonScalarCarrier.
ZC_TEST("MonoInstanceBody.rejectsReceiverNominalUserLocal") {
  MonoCoreFixture fixture;
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto dog = closedNominal(fixture, fixture.structDefinition("Dog"_zc));
  const auto receiver = referenceTo(fixture, tpsem::Mutability::Const, dog);
  const auto method = fixture.functionDefinition("dog_method"_zc);
  zc::Vector<MirLocalDeclaration> locals;
  locals.add(localDecl(1, MirLocalKind::Parameter, receiver));
  locals.add(localDecl(2, MirLocalKind::UserLocal, dog));
  locals.add(localDecl(3, MirLocalKind::FunctionResult, i32));
  auto body = functionWithLocals(method, i32, zc::mv(locals));
  zc::Vector<GenericParameterKey> noKeys;

  auto rejection = validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoBodyRejectionKind::NonScalarCarrier);
}

MirFunction statementBody(DefId owner, identity::SemanticTypeId scalar, MirStatement&& statement) {
  zc::Vector<MirStatement> statements;
  statements.add(zc::mv(statement));
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(
      MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements), MirTerminator::returnVoid(span())});
  return functionWithBlocks(owner, scalar, zc::mv(blocks));
}

ZC_TEST("MonoInstanceBody.rejectsBorrowCreationStatement") {
  MonoCoreFixture fixture;
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto genericDef = fixture.functionDefinition("borrow_body"_zc);
  auto statement = MirStatement::borrowCreation(placeOf(localId(1), i32), MirBorrowKind::Shared,
                                                placeOf(localId(1), i32), span());
  auto body = statementBody(genericDef, i32, zc::mv(statement));
  zc::Vector<GenericParameterKey> noKeys;

  auto rejection = validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoBodyRejectionKind::BorrowCreationStatement);
}

ZC_TEST("MonoInstanceBody.rejectsUnsafeScopeBoundaryStatement") {
  MonoCoreFixture fixture;
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto genericDef = fixture.functionDefinition("unsafe_body"_zc);
  auto statement =
      MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter, scopeId(1), span());
  auto body = statementBody(genericDef, i32, zc::mv(statement));
  zc::Vector<GenericParameterKey> noKeys;

  auto rejection = validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind ==
            MonoBodyRejectionKind::UnsafeScopeBoundaryStatement);
}

ZC_TEST("MonoInstanceBody.rejectsDeinitializeStatement") {
  MonoCoreFixture fixture;
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto genericDef = fixture.functionDefinition("deinit_body"_zc);
  auto statement = MirStatement::deinitialize(placeOf(localId(1), i32), span());
  auto body = statementBody(genericDef, i32, zc::mv(statement));
  zc::Vector<GenericParameterKey> noKeys;

  auto rejection = validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoBodyRejectionKind::DeinitializeStatement);
}

ZC_TEST("MonoInstanceBody.acceptsAdmittedScalarBodyWithNoActivationCalls") {
  MonoCoreFixture fixture;
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto genericDef = fixture.functionDefinition("plain_body"_zc);
  auto body = voidFunction(genericDef, i32);
  zc::Vector<GenericParameterKey> noKeys;

  ZC_EXPECT(validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store()) == zc::none);
}

ZC_TEST("MonoInstanceBody.acceptsUnitResultAndDiscardedTemporary") {
  MonoCoreFixture fixture;
  const auto unit = fixture.primitive(tpsem::PrimitiveKind::Unit);
  const auto genericDef = fixture.functionDefinition("unit_body"_zc);
  auto statement = MirStatement::deinitialize(placeOf(localId(1), unit), span());
  auto body = statementBody(genericDef, unit, zc::mv(statement));
  body.locals[0].kind = MirLocalKind::Temporary;
  zc::Vector<GenericParameterKey> noKeys;

  ZC_EXPECT(validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store()) == zc::none);

  body.locals[0].kind = MirLocalKind::Parameter;
  const auto rejection = validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store());
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoBodyRejectionKind::NonScalarCarrier);
}

ZC_TEST("MonoInstanceBody.acceptsI64ScalarCarrier") {
  MonoCoreFixture fixture;
  const auto i64 = fixture.primitive(tpsem::PrimitiveKind::I64);
  const auto genericDef = fixture.functionDefinition("plain_i64_body"_zc);
  auto body = voidFunction(genericDef, i64);
  zc::Vector<GenericParameterKey> noKeys;

  ZC_EXPECT(validateInstanceBody(body, noKeys.asPtr(), {}, fixture.store()) == zc::none);
}

ZC_TEST("MonoCallEdges.rejectsArityMismatchAgainstCalleeGenericParameters") {
  MonoCoreFixture fixture;
  FakeProvider provider(fixture);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto genericDef = fixture.functionDefinition("identity"_zc);
  const auto key = fixture.genericKey(genericDef, 0);
  const auto parameter = fixture.typeParameter(key);
  zc::Vector<GenericParameterKey> twoKeys;
  twoKeys.add(key.clone());
  twoKeys.add(fixture.genericKey(genericDef, 1));
  provider.setTemplate(genericDef, voidFunction(genericDef, parameter), zc::mv(twoKeys));
  provider.addSubstitution(key.clone(), i32);
  provider.addEmptyWitness();
  provider.freeze();
  const auto instance =
      fixture.instance(genericDef, provider.substitutionAt(0), provider.witnessAt(0));
  auto body = callingRoot(genericDef, parameter, MirCallableIdentity::instance(instance));

  auto rejection = validateCallEdges(body, provider, [](InstanceId) { return true; });
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoEdgeRejectionKind::ArityMismatch);
}

ZC_TEST("MonoCallEdges.rejectsParameterKeyMismatch") {
  MonoCoreFixture fixture;
  FakeProvider provider(fixture);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto genericDef = fixture.functionDefinition("identity"_zc);
  const auto expectedKey = fixture.genericKey(genericDef, 0);
  const auto foreignKey = fixture.genericKey(genericDef, 1);
  const auto parameter = fixture.typeParameter(expectedKey);
  zc::Vector<GenericParameterKey> expectedKeys;
  expectedKeys.add(expectedKey.clone());
  provider.setTemplate(genericDef, voidFunction(genericDef, parameter), zc::mv(expectedKeys));
  provider.addSubstitution(foreignKey.clone(), i32);
  provider.addEmptyWitness();
  provider.freeze();
  const auto instance =
      fixture.instance(genericDef, provider.substitutionAt(0), provider.witnessAt(0));
  auto body = callingRoot(genericDef, parameter, MirCallableIdentity::instance(instance));

  auto rejection = validateCallEdges(body, provider, [](InstanceId) { return true; });
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoEdgeRejectionKind::ParameterKeyMismatch);
}

ZC_TEST("MonoCallEdges.rejectsEdgeThatIsNotAMemberOfThePublishedSet") {
  MonoCoreFixture fixture;
  FakeProvider provider(fixture);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto genericDef = fixture.functionDefinition("identity"_zc);
  const auto key = fixture.genericKey(genericDef, 0);
  const auto parameter = fixture.typeParameter(key);
  zc::Vector<GenericParameterKey> keys;
  keys.add(key.clone());
  provider.setTemplate(genericDef, voidFunction(genericDef, parameter), zc::mv(keys));
  provider.addSubstitution(key.clone(), i32);
  provider.addEmptyWitness();
  provider.freeze();
  const auto instance =
      fixture.instance(genericDef, provider.substitutionAt(0), provider.witnessAt(0));
  auto body = callingRoot(genericDef, parameter, MirCallableIdentity::instance(instance));

  auto rejection = validateCallEdges(body, provider, [](InstanceId) { return false; });
  ZC_REQUIRE(rejection != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(rejection).kind == MonoEdgeRejectionKind::EdgeNotClosed);
}

ZC_TEST("MonoTypeWalk.visitsEverySemanticTypeSlotFamily") {
  MonoCoreFixture fixture;
  const auto genericDef = fixture.functionDefinition("walked"_zc);
  const auto fieldDef = fixture.functionDefinition("field"_zc);
  const auto key = fixture.genericKey(genericDef, 0);
  const auto parameter = fixture.typeParameter(key);
  // Result (1) and one local (1).
  zc::Vector<MirLocalDeclaration> locals;
  locals.add(
      MirLocalDeclaration{localId(1), MirLocalKind::FunctionResult, parameter, scopeId(1), span()});
  locals.add(
      MirLocalDeclaration{localId(2), MirLocalKind::UserLocal, parameter, scopeId(1), span()});
  // Place with one field projection: root + result + projection input + result (4).
  zc::Vector<MirProjection> projections;
  projections.add(MirProjection::field(fieldDef, parameter, parameter));
  MirPlace destination(localId(2), parameter, zc::mv(projections), parameter);
  // Comparison rvalue: left constant, right constant, result (3).
  MirRvalue comparison = MirRvalue::comparison(
      mir::MirComparisonOperator::Eq, MirOperand::constant(parameter, integerConst(1)),
      MirOperand::constant(parameter, integerConst(2)), parameter);
  zc::Vector<MirStatement> statements;
  statements.add(MirStatement::assign(zc::mv(destination), zc::mv(comparison),
                                      MirInitializationKind::Initialize, span()));
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(
      MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements), MirTerminator::returnVoid(span())});
  zc::Vector<MirSourceScope> scopes;
  scopes.add(MirSourceScope{scopeId(1), zc::none, span()});
  MirFunction body{genericDef,
                   MirFunctionKind::Function,
                   identity::DefinitionKind::Function,
                   parameter,
                   span(),
                   zc::mv(scopes),
                   zc::mv(locals),
                   zc::mv(blocks)};

  uint64_t count = 0;
  forEachFunctionTypeSlot(body, [&](identity::SemanticTypeId) { ++count; });
  // Result (1), two locals (2), one projected place (4), one comparison rvalue (3).
  ZC_EXPECT(count == 10);
}

ZC_TEST("MonoTaskTerminator.cloneTemplateFunctionPreservesTaskSpawnAndJoin") {
  MonoCoreFixture fixture;
  const auto i64 = fixture.primitive(tpsem::PrimitiveKind::I64);
  const auto owner = fixture.functionDefinition("task_owner"_zc);
  const auto entry = fixture.functionDefinition("task_entry"_zc);

  zc::Vector<MirSourceScope> scopes;
  scopes.add(MirSourceScope{scopeId(1), zc::none, span()});
  zc::Vector<MirLocalDeclaration> locals;
  locals.add(MirLocalDeclaration{localId(1), MirLocalKind::UserLocal, i64, scopeId(1), span()});
  locals.add(MirLocalDeclaration{localId(2), MirLocalKind::UserLocal, i64, scopeId(1), span()});

  // Block 1: TaskSpawn writes the handle local and continues to block 2.
  auto spawnTerminator = MirTerminator::taskSpawn(MirCallableIdentity::source(entry),
                                                  MirOperand::constant(i64, integerConst(21)),
                                                  placeOf(localId(1), i64), blockId(2), span());
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(
      MirBasicBlock{blockId(1), scopeId(1), zc::Vector<MirStatement>(), zc::mv(spawnTerminator)});
  // Block 2: TaskJoin moves the handle into the result local and continues to
  // block 3.
  zc::Vector<MirProjection> handleProjections;
  auto joinTerminator = MirTerminator::taskJoin(
      MirOperand::move(MirPlace(localId(1), i64, zc::mv(handleProjections), i64)),
      placeOf(localId(2), i64), blockId(3), span());
  blocks.add(
      MirBasicBlock{blockId(2), scopeId(1), zc::Vector<MirStatement>(), zc::mv(joinTerminator)});
  // Block 3: void return closes the CFG.
  blocks.add(MirBasicBlock{blockId(3), scopeId(1), zc::Vector<MirStatement>(),
                           MirTerminator::returnVoid(span())});
  MirFunction body{owner,
                   MirFunctionKind::Function,
                   identity::DefinitionKind::Function,
                   i64,
                   span(),
                   zc::mv(scopes),
                   zc::mv(locals),
                   zc::mv(blocks)};

  // The full type-slot walk must handle the task terminators rather than skip
  // them; the count stays stable across a clone since cloning preserves every
  // carrier type.
  const uint64_t originalCarriers = countFunctionTypeCarriers(body);
  ZC_EXPECT(originalCarriers > 0);

  auto cloned = cloneTemplateFunction(body);
  ZC_REQUIRE(cloned.blocks.size() == 3);
  ZC_EXPECT(cloned.blocks[0].terminator.kind() == mir::MirTerminatorKind::TaskSpawn);
  const auto& clonedSpawn = cloned.blocks[0].terminator.taskSpawnValue();
  ZC_EXPECT(clonedSpawn.entry.isSourceFor(entry));
  ZC_EXPECT(clonedSpawn.argument.kind() == mir::MirOperandKind::Constant);
  ZC_EXPECT(clonedSpawn.destination.local() == localId(1));
  ZC_EXPECT(clonedSpawn.normalTarget == blockId(2));
  ZC_EXPECT(cloned.blocks[1].terminator.kind() == mir::MirTerminatorKind::TaskJoin);
  const auto& clonedJoin = cloned.blocks[1].terminator.taskJoinValue();
  ZC_EXPECT(clonedJoin.handle.kind() == mir::MirOperandKind::Move);
  ZC_EXPECT(clonedJoin.destination.local() == localId(2));
  ZC_EXPECT(clonedJoin.normalTarget == blockId(3));
  ZC_EXPECT(cloned.blocks[2].terminator.kind() == mir::MirTerminatorKind::Return);
  ZC_EXPECT(countFunctionTypeCarriers(cloned) == originalCarriers);
}

ZC_TEST("MonoTypeWalk substitutes projections and preserves MIR statement payloads") {
  MonoCoreFixture fixture;
  const auto owner = fixture.functionDefinition("projected"_zc);
  const auto field = fixture.functionDefinition("field"_zc);
  const auto variant = fixture.functionDefinition("variant"_zc);
  auto key = fixture.genericKey(owner, 0);
  const auto parameter = fixture.typeParameter(key);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);

  // Use a synthetic projection chain to exercise the raw clone contract.
  zc::Vector<MirProjection> projections;
  projections.add(MirProjection::dereference(parameter, parameter));
  projections.add(MirProjection::downcast(variant, parameter, parameter));
  projections.add(MirProjection::field(field, parameter, parameter));
  projections.add(MirProjection::index(localId(3), parameter, parameter));
  projections.add(ZC_REQUIRE_NONNULL(MirProjection::subslice(2, 5, parameter, parameter)));
  MirPlace projected(localId(2), parameter, zc::mv(projections), parameter);

  zc::Vector<MirStatement> statements;
  statements.add(MirStatement::storageLive(localId(2), span()));
  statements.add(
      MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Enter, scopeId(1), span()));
  statements.add(MirStatement::borrowCreation(placeOf(localId(1), parameter), MirBorrowKind::Shared,
                                              projected.clone(), span()));
  statements.add(MirStatement::setDiscriminant(projected.clone(), variant, span()));
  statements.add(MirStatement::assign(placeOf(localId(1), parameter),
                                      MirRvalue::use(MirOperand::copy(projected.clone())),
                                      MirInitializationKind::Overwrite, span()));
  statements.add(MirStatement::deinitialize(zc::mv(projected), span()));
  statements.add(
      MirStatement::unsafeScopeBoundary(MirUnsafeScopeBoundaryKind::Exit, scopeId(1), span()));
  statements.add(MirStatement::storageDead(localId(2), span()));

  zc::Vector<MirBasicBlock> blocks;
  blocks.add(
      MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements), MirTerminator::returnVoid(span())});
  auto original = functionWithBlocks(owner, parameter, zc::mv(blocks));
  auto instance = cloneTemplateFunction(original);
  const tpsem::TypeSubstitution substitution[] = {{zc::mv(key), i32}};
  uint64_t rewritten = 0;
  ZC_REQUIRE(substituteFunctionTypes(instance, zc::arrayPtr(substitution), fixture.store(),
                                     rewritten) == zc::none);
  // Result and local (2), three projected places (36), borrow and assignment
  // destinations (4), and the deinitialized projected place (12).
  ZC_EXPECT(rewritten == 54);
  ZC_EXPECT(countFunctionTypeCarriers(instance) == rewritten);
  forEachFunctionTypeSlot(instance, [&](auto type) { ZC_EXPECT(type == i32); });
  forEachFunctionTypeSlot(original, [&](auto type) { ZC_EXPECT(type == parameter); });

  const auto& cloned = instance.blocks[0].statements;
  ZC_REQUIRE(cloned.size() == 8);
  ZC_EXPECT(cloned[0].kind() == mir::MirStatementKind::StorageLive);
  ZC_EXPECT(cloned[0].storageLocal() == localId(2));
  ZC_EXPECT(cloned[1].unsafeScopeBoundaryValue().kind == MirUnsafeScopeBoundaryKind::Enter);
  ZC_EXPECT(cloned[2].borrowCreationValue().kind == MirBorrowKind::Shared);
  ZC_EXPECT(cloned[3].setDiscriminantValue().variant == variant);
  const auto& assignment = cloned[4].assignmentValue();
  ZC_EXPECT(assignment.initialization == MirInitializationKind::Overwrite);
  ZC_REQUIRE(assignment.value.useValue().operand.kind() == mir::MirOperandKind::Copy);
  const auto& path = assignment.value.useValue().operand.place();
  ZC_EXPECT(path.local() == localId(2));
  ZC_REQUIRE(path.projections().size() == 5);
  ZC_EXPECT(path.projections()[0].kind() == mir::MirProjectionKind::Dereference);
  ZC_EXPECT(path.projections()[1].downcastValue().variant == variant);
  ZC_EXPECT(path.projections()[2].fieldValue().field == field);
  ZC_EXPECT(path.projections()[3].indexValue().index == localId(3));
  ZC_EXPECT(path.projections()[4].subsliceValue().first == 2);
  ZC_EXPECT(path.projections()[4].subsliceValue().pastLast == 5);
  ZC_EXPECT(cloned[5].deinitializeValue().destination.local() == localId(2));
  ZC_EXPECT(cloned[6].unsafeScopeBoundaryValue().kind == MirUnsafeScopeBoundaryKind::Exit);
  ZC_EXPECT(cloned[7].kind() == mir::MirStatementKind::StorageDead);
  ZC_EXPECT(cloned[7].storageLocal() == localId(2));
  for (const auto& statement : cloned) { ZC_EXPECT(statement.sourceSpan() == span()); }
}

ZC_TEST("MonoTypeWalk rewrites rvalue and call carriers without altering the control flow") {
  MonoCoreFixture fixture;
  const auto owner = fixture.functionDefinition("body"_zc);
  const auto record = fixture.functionDefinition("record"_zc);
  const auto field = fixture.functionDefinition("field"_zc);
  const auto target = fixture.functionDefinition("target"_zc);
  auto key = fixture.genericKey(owner, 0);
  const auto parameter = fixture.typeParameter(key);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto boolean = fixture.primitive(tpsem::PrimitiveKind::Bool);

  const auto literal = [&](uint8_t magnitude) {
    return MirOperand::constant(parameter, integerConst(magnitude));
  };
  const auto destination = [&] { return placeOf(localId(1), parameter); };
  const auto operand = [&] { return MirOperand::copy(destination()); };
  const auto arguments = [&] {
    zc::Vector<MirOperand> args;
    args.add(literal(9));
    return args;
  };
  zc::Vector<MirStatement> statements;
  const auto assign = [&](MirRvalue value) {
    statements.add(MirStatement::assign(destination(), zc::mv(value),
                                        MirInitializationKind::Initialize, span()));
  };
  zc::Vector<mir::MirNominalAggregateElement> elements;
  elements.add(mir::MirNominalAggregateElement{field, literal(17)});
  assign(MirRvalue::nominalAggregate(record, parameter, zc::mv(elements)));
  assign(MirRvalue::comparison(mir::MirComparisonOperator::Lt, operand(), literal(3), boolean));
  assign(MirRvalue::erase(operand(), parameter, parameter));
  assign(MirRvalue::errorUnion(parameter, parameter, boolean, 0, literal(4)));
  assign(MirRvalue::extractField(operand(), 1, parameter));
  assign(MirRvalue::discriminant(destination(), boolean));
  assign(MirRvalue::functionAddress(target, parameter));

  zc::Vector<mir::MirSwitchIntArm> arms;
  arms.add(mir::MirSwitchIntArm{integerConst(7), blockId(2)});
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements),
                           MirTerminator::switchInt(operand(), zc::mv(arms), blockId(6), span())});
  blocks.add(
      MirBasicBlock{blockId(2),
                    scopeId(1),
                    {},
                    MirTerminator::indirectCall(record, target, operand(), arguments(),
                                                MirCallEffect::activateMutableReceiver(localId(1)),
                                                destination(), blockId(3), blockId(6), span())});
  blocks.add(MirBasicBlock{
      blockId(3),
      scopeId(1),
      {},
      MirTerminator::codePointerCall(operand(), arguments(), MirCallEffect::noActivation(),
                                     destination(), blockId(4), zc::none, span())});
  blocks.add(MirBasicBlock{
      blockId(4),
      scopeId(1),
      {},
      callTerminator(MirCallableIdentity::source(target), parameter, localId(1), blockId(5))});
  blocks.add(
      MirBasicBlock{blockId(5), scopeId(1), {}, MirTerminator::gotoTarget(blockId(7), span())});
  blocks.add(MirBasicBlock{blockId(6), scopeId(1), {}, MirTerminator::forcedUnwrapPanic(span())});
  blocks.add(
      MirBasicBlock{blockId(7), scopeId(1), {}, MirTerminator::returnValue(operand(), span())});
  auto original = functionWithBlocks(owner, parameter, zc::mv(blocks));
  auto instance = cloneTemplateFunction(original);
  const tpsem::TypeSubstitution substitution[] = {{zc::mv(key), i32}};
  uint64_t rewritten = 0;
  ZC_REQUIRE(substituteFunctionTypes(instance, zc::arrayPtr(substitution), fixture.store(),
                                     rewritten) == zc::none);
  ZC_EXPECT(rewritten == 54);
  ZC_EXPECT(countFunctionTypeCarriers(instance) == rewritten);
  uint64_t boolSlots = 0;
  forEachFunctionTypeSlot(instance, [&](auto type) {
    ZC_EXPECT(type == i32 || type == boolean);
    if (type == boolean) ++boolSlots;
  });
  ZC_EXPECT(boolSlots == 3);
  ZC_EXPECT(original.resultType == parameter);
  ZC_EXPECT(instance.owner == owner);
  const auto& cloned = instance.blocks[0].statements;
  ZC_REQUIRE(cloned.size() == 7);
  const auto& aggregate = cloned[0].assignmentValue().value.nominalAggregateValue();
  ZC_EXPECT(aggregate.definition == record);
  ZC_REQUIRE(aggregate.elements.size() == 1);
  ZC_EXPECT(aggregate.elements[0].field == field);
  ZC_EXPECT(aggregate.elements[0].operand.constantValue().type == i32);
  ZC_EXPECT(cloned[1].assignmentValue().value.comparisonValue().op ==
            mir::MirComparisonOperator::Lt);
  const auto& erasure = cloned[2].assignmentValue().value.eraseValue();
  ZC_EXPECT(erasure.sourceType == i32 && erasure.targetType == i32);
  const auto& error = cloned[3].assignmentValue().value.errorUnionValue();
  ZC_EXPECT(error.tag == 0 && error.successType == i32 && error.residualType == boolean);
  ZC_EXPECT(cloned[4].assignmentValue().value.extractFieldValue().fieldIndex == 1);
  ZC_EXPECT(cloned[5].assignmentValue().value.discriminantValue().source.local() == localId(1));
  ZC_EXPECT(cloned[6].assignmentValue().value.functionAddressValue().function == target);

  const auto& branch = instance.blocks[0].terminator.switchIntValue();
  ZC_EXPECT(branch.defaultTarget == blockId(6));
  ZC_REQUIRE(branch.arms.size() == 1);
  ZC_EXPECT(branch.arms[0].target == blockId(2));
  const auto& matched = ZC_REQUIRE_NONNULL(branch.arms[0].value.integerValue());
  ZC_REQUIRE(matched.magnitude.size() == 1);
  ZC_EXPECT(matched.magnitude[0] == 7);
  const auto& dynamic = instance.blocks[1].terminator.indirectCallValue();
  ZC_EXPECT(dynamic.interface == record && dynamic.method == target);
  ZC_EXPECT(dynamic.effect.activatedMutableReceiver() == localId(1));
  ZC_EXPECT(dynamic.normalTarget == blockId(3) && dynamic.unwindTarget == blockId(6));
  const auto& pointer = instance.blocks[2].terminator.codePointerCallValue();
  ZC_EXPECT(pointer.function.place().resultType() == i32);
  ZC_EXPECT(pointer.normalTarget == blockId(4) && pointer.unwindTarget == zc::none);
  ZC_EXPECT(instance.blocks[3].terminator.callValue().callee.isSourceFor(target));
  ZC_EXPECT(instance.blocks[4].terminator.gotoValue().target == blockId(7));
  const auto& panic = instance.blocks[5].terminator;
  ZC_REQUIRE(panic.kind() == mir::MirTerminatorKind::Unreachable);
  ZC_EXPECT(panic.unreachableValue().kind == mir::MirUnreachableKind::ForcedUnwrapPanic);
  ZC_EXPECT(panic.sourceSpan() == span());
  ZC_EXPECT(ZC_REQUIRE_NONNULL(instance.blocks[6].terminator.returnValue().value).place().local() ==
            localId(1));
}

ZC_TEST("MonoTypeWalk substitutes the operand and both types of a raw pointer cast") {
  MonoCoreFixture fixture;
  const auto owner = fixture.functionDefinition("freeze"_zc);
  auto key = fixture.genericKey(owner, 0);
  const auto parameter = fixture.typeParameter(key);
  const auto source = fixture.rawPointer(tpsem::Mutability::Mutable, parameter);
  const auto target = fixture.rawPointer(tpsem::Mutability::Const, parameter);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto mutableI32 = fixture.rawPointer(tpsem::Mutability::Mutable, i32);
  const auto constI32 = fixture.rawPointer(tpsem::Mutability::Const, i32);

  // Model fn freeze<T>(p: *mut T) -> *const T { return p as *const T; }.
  const auto castStatement = [&](identity::SemanticTypeId castTarget) {
    auto cast = MirRvalue::pointerCast(MirOperand::copy(placeOf(localId(1), source)), source,
                                       castTarget, checker::checked::CastKind::RawMutToConst);
    return MirStatement::assign(placeOf(localId(2), target), zc::mv(cast),
                                MirInitializationKind::Initialize, span());
  };
  zc::Vector<MirStatement> statements;
  statements.add(castStatement(target));
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(MirBasicBlock{
      blockId(1), scopeId(1), zc::mv(statements),
      MirTerminator::returnValue(MirOperand::copy(placeOf(localId(2), target)), span())});
  auto original = functionWithBlocks(owner, target, zc::mv(blocks));
  original.locals[0] =
      MirLocalDeclaration{localId(1), MirLocalKind::Parameter, source, scopeId(1), span()};
  original.locals.add(
      MirLocalDeclaration{localId(2), MirLocalKind::FunctionResult, target, scopeId(1), span()});

  auto instance = cloneTemplateFunction(original);
  const tpsem::TypeSubstitution substitution[] = {{zc::mv(key), i32}};
  uint64_t rewritten = 0;
  ZC_REQUIRE(substituteFunctionTypes(instance, zc::arrayPtr(substitution), fixture.store(),
                                     rewritten) == zc::none);
  // Result and locals (3), destination and source places (4), cast types (2), return place (2).
  ZC_EXPECT(rewritten == 11);
  ZC_EXPECT(countFunctionTypeCarriers(instance) == rewritten);
  forEachFunctionTypeSlot(instance,
                          [&](auto type) { ZC_EXPECT(type == mutableI32 || type == constI32); });
  forEachFunctionTypeSlot(original,
                          [&](auto type) { ZC_EXPECT(type == source || type == target); });
  const auto& statement = instance.blocks[0].statements[0];
  ZC_EXPECT(statement.sourceSpan() == span());
  const auto& assignment = statement.assignmentValue();
  ZC_EXPECT(assignment.destination.resultType() == constI32);
  ZC_REQUIRE(assignment.value.kind() == mir::MirRvalueKind::PointerCast);
  const auto& cast = assignment.value.pointerCastValue();
  ZC_EXPECT(cast.kind == checker::checked::CastKind::RawMutToConst);
  ZC_EXPECT(cast.sourceType == mutableI32);
  ZC_EXPECT(cast.targetType == constI32);
  ZC_REQUIRE(cast.source.kind() == mir::MirOperandKind::Copy);
  ZC_EXPECT(cast.source.place().local() == localId(1));
  ZC_EXPECT(cast.source.place().resultType() == cast.sourceType);

  MonoCoreFixture foreign;
  const auto foreignI32 = foreign.primitive(tpsem::PrimitiveKind::I32);
  auto invalid = cloneTemplateFunction(original);
  invalid.blocks[0].statements[0] =
      castStatement(foreign.rawPointer(tpsem::Mutability::Const, foreignI32));
  auto failure =
      substituteFunctionTypes(invalid, zc::arrayPtr(substitution), fixture.store(), rewritten);
  ZC_EXPECT(ZC_REQUIRE_NONNULL(failure).kind() == identity::IdentityInvariantKind::ForeignContext);
  ZC_EXPECT(rewritten == 11);
}

ZC_TEST("MonoTypeWalk rejects a foreign carrier without charging the node budget") {
  MonoCoreFixture fixture;
  MonoCoreFixture foreign;
  const auto owner = fixture.functionDefinition("body"_zc);
  const auto result = fixture.primitive(tpsem::PrimitiveKind::I32);
  auto body = voidFunction(owner, result);
  body.locals[0].type = foreign.primitive(tpsem::PrimitiveKind::I32);
  uint64_t count = 19;
  const tpsem::TypeSubstitution substitution[] = {{fixture.genericKey(owner, 0), result}};
  auto failure = substituteFunctionTypes(body, zc::arrayPtr(substitution), fixture.store(), count);
  const auto& invariant = ZC_REQUIRE_NONNULL(failure);
  ZC_EXPECT(invariant.kind() == identity::IdentityInvariantKind::ForeignContext);
  ZC_EXPECT(count == 19);
  ZC_EXPECT(body.resultType == result);
}

ZC_TEST("MonoTypeWalk substitutes global-load and global-address carriers") {
  MonoCoreFixture fixture;
  const auto owner = fixture.functionDefinition("global_reader"_zc);
  const auto globalDefinition = fixture.functionDefinition("module_global"_zc);
  const auto field = fixture.functionDefinition("global_field"_zc);
  auto key = fixture.genericKey(owner, 0);
  const auto parameter = fixture.typeParameter(key);
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto reference = referenceTo(fixture, tpsem::Mutability::Const, parameter);
  const auto concreteReference = referenceTo(fixture, tpsem::Mutability::Const, i32);

  zc::Vector<MirProjection> projections;
  projections.add(MirProjection::field(field, parameter, parameter));
  projections.add(MirProjection::index(localId(1), parameter, parameter));

  zc::Vector<MirStatement> statements;
  statements.add(MirStatement::assign(placeOf(localId(1), parameter),
                                      MirRvalue::globalLoad(globalDefinition, parameter),
                                      MirInitializationKind::Initialize, span()));
  statements.add(
      MirStatement::assign(placeOf(localId(2), reference),
                           MirRvalue::globalAddr(globalDefinition, zc::mv(projections), reference),
                           MirInitializationKind::Initialize, span()));
  zc::Vector<MirBasicBlock> blocks;
  blocks.add(
      MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements), MirTerminator::returnVoid(span())});
  auto original = functionWithBlocks(owner, parameter, zc::mv(blocks));
  original.locals.add(
      MirLocalDeclaration{localId(2), MirLocalKind::UserLocal, reference, scopeId(1), span()});

  auto instance = cloneTemplateFunction(original);
  const tpsem::TypeSubstitution substitution[] = {{zc::mv(key), i32}};
  uint64_t rewritten = 0;
  ZC_REQUIRE(substituteFunctionTypes(instance, zc::arrayPtr(substitution), fixture.store(),
                                     rewritten) == zc::none);
  ZC_EXPECT(rewritten == 13);
  ZC_EXPECT(countFunctionTypeCarriers(instance) == rewritten);
  uint64_t referenceSlots = 0;
  forEachFunctionTypeSlot(instance, [&](auto type) {
    ZC_EXPECT(type == i32 || type == concreteReference);
    if (type == concreteReference) ++referenceSlots;
  });
  ZC_EXPECT(referenceSlots == 4);
  ZC_EXPECT(countFunctionTypeCarriers(original) == 13);
  forEachFunctionTypeSlot(original,
                          [&](auto type) { ZC_EXPECT(type == parameter || type == reference); });

  const auto& cloned = instance.blocks[0].statements;
  ZC_REQUIRE(cloned.size() == 2);
  const auto& loadAssignment = cloned[0].assignmentValue();
  ZC_REQUIRE(loadAssignment.value.kind() == mir::MirRvalueKind::GlobalLoad);
  const auto& load = loadAssignment.value.globalLoadValue();
  ZC_EXPECT(load.global == globalDefinition);
  ZC_EXPECT(load.resultType == i32);
  const auto& addressAssignment = cloned[1].assignmentValue();
  ZC_REQUIRE(addressAssignment.value.kind() == mir::MirRvalueKind::GlobalAddr);
  const auto& address = addressAssignment.value.globalAddrValue();
  ZC_EXPECT(address.global == globalDefinition);
  ZC_EXPECT(address.resultType == concreteReference);
  ZC_REQUIRE(address.projections.size() == 2);
  ZC_EXPECT(address.projections[0].kind() == mir::MirProjectionKind::Field);
  ZC_EXPECT(address.projections[0].fieldValue().field == field);
  ZC_EXPECT(address.projections[0].inputType() == i32);
  ZC_EXPECT(address.projections[0].resultType() == i32);
  ZC_EXPECT(address.projections[1].kind() == mir::MirProjectionKind::Index);
  ZC_EXPECT(address.projections[1].indexValue().index == localId(1));
  ZC_EXPECT(address.projections[1].inputType() == i32);
  ZC_EXPECT(address.projections[1].resultType() == i32);
}

ZC_TEST("MonoTypeWalk rejects foreign global-load and global-address carriers") {
  MonoCoreFixture fixture;
  MonoCoreFixture foreign;
  const auto owner = fixture.functionDefinition("foreign_globals"_zc);
  const auto globalDefinition = fixture.functionDefinition("module_global"_zc);
  const auto field = fixture.functionDefinition("global_field"_zc);
  auto key = fixture.genericKey(owner, 0);
  auto substitutionKey = key.clone();
  const auto i32 = fixture.primitive(tpsem::PrimitiveKind::I32);
  const auto foreignI32 = foreign.primitive(tpsem::PrimitiveKind::I32);
  const auto concreteReference = referenceTo(fixture, tpsem::Mutability::Const, i32);
  const auto foreignReference = referenceTo(foreign, tpsem::Mutability::Const, foreignI32);
  const tpsem::TypeSubstitution substitution[] = {{zc::mv(substitutionKey), i32}};

  const auto expectForeignRejection = [&](MirRvalue value) {
    zc::Vector<MirStatement> statements;
    statements.add(MirStatement::assign(placeOf(localId(1), i32), zc::mv(value),
                                        MirInitializationKind::Initialize, span()));
    zc::Vector<MirBasicBlock> blocks;
    blocks.add(MirBasicBlock{blockId(1), scopeId(1), zc::mv(statements),
                             MirTerminator::returnVoid(span())});
    auto body = functionWithBlocks(owner, i32, zc::mv(blocks));
    auto instance = cloneTemplateFunction(body);
    uint64_t rewritten = 7;
    auto failure =
        substituteFunctionTypes(instance, zc::arrayPtr(substitution), fixture.store(), rewritten);
    const auto& invariant = ZC_REQUIRE_NONNULL(failure);
    ZC_EXPECT(invariant.kind() == identity::IdentityInvariantKind::ForeignContext);
    ZC_EXPECT(rewritten == 7);
  };

  expectForeignRejection(MirRvalue::globalLoad(globalDefinition, foreignI32));
  expectForeignRejection(
      MirRvalue::globalAddr(globalDefinition, zc::Vector<MirProjection>(), foreignReference));
  zc::Vector<MirProjection> projections;
  projections.add(MirProjection::field(field, foreignI32, foreignI32));
  expectForeignRejection(
      MirRvalue::globalAddr(globalDefinition, zc::mv(projections), concreteReference));
}

}  // namespace zomlang::compiler::mono
