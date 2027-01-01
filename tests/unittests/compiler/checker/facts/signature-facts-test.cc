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

#include "compiler/checker/facts/signature-facts.h"

#include "compiler/ast/generated/node-payload.h"
#include "compiler/basic/crypto/sha256.h"
#include "compiler/checker/admission/surface-admission.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"
#include "tests/unittests/compiler/checker/facts/signature-facts-test-support.h"
#include "tests/unittests/compiler/test-semantic-identities.h"
#include "zc/core/encoding.h"
#include "zc/core/time.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::checker::signature {
namespace {

using namespace test;
using namespace tests::test_identity_detail;

ZC_TEST("SignatureFactsBuilder publishes source types and nominal members") {
  constexpr auto source = R"zom(class RecoveryOwner {}
alias Count = i32;
class Parent {}
class Child : Parent {
  public mut example: Count;
  protected static let enabled: bool = true;
}
error ParseError { code: u32; }
enum Event<T> { Idle, Payload(T), Ready = 10, }
interface Walk { fn step(this); }
interface Read { fn read(this); }
interface Mark {}
interface WithAssociated : Walk + Read {
  type Item<T> : Walk + Read + Mark = T;
}
)zom"_zc;
  SourceFactsFixture fixture(source);
  size_t aliases = 0;
  size_t derivedClasses = 0;
  size_t errors = 0;
  size_t protectedStaticFields = 0;
  size_t variants = 0;
  size_t associatedTypes = 0;
  for (const auto& signature : fixture.signatureFacts().signatures()) {
    const auto& payload = signature.payload.variant();
    if (payload.is<TypeAliasSignature>()) {
      ++aliases;
      const auto target = payload.get<TypeAliasSignature>().target;
      auto lookup = fixture.session.semanticTypes().get(target);
      ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
      const auto& data = lookup.get<type::SemanticTypeLookup>().data();
      ZC_REQUIRE(data.is<type::semantic::PrimitiveTypeData>());
      ZC_EXPECT(data.get<type::semantic::PrimitiveTypeData>().kind == PrimitiveKind::I32);
    } else if (payload.is<NominalSignature>() && payload.get<NominalSignature>().base != zc::none) {
      ++derivedClasses;
      ZC_EXPECT(payload.get<NominalSignature>().declaredFields.size() == 2);
    } else if (signature.definitionKind == identity::DefinitionKind::Error) {
      ++errors;
      ZC_REQUIRE(payload.is<NominalSignature>());
      ZC_EXPECT(payload.get<NominalSignature>().declaredFields.size() == 1);
    } else if (signature.definitionKind == identity::DefinitionKind::Field &&
               signature.scope.variant().is<MemberSignatureScope>() &&
               signature.scope.variant().get<MemberSignatureScope>().visibility ==
                   MemberVisibility::Protected) {
      ++protectedStaticFields;
      ZC_REQUIRE(signature.modifiers.size() == 1);
      ZC_EXPECT(signature.modifiers[0] == SignatureModifier::Static);
    } else if (payload.is<EnumVariantSignature>()) {
      ++variants;
    } else if (payload.is<AssociatedTypeSignature>()) {
      ++associatedTypes;
      const auto& item = payload.get<AssociatedTypeSignature>();
      ZC_EXPECT(item.genericParameters.size() == 1);
      ZC_EXPECT(item.bounds.size() == 2);
      ZC_EXPECT(item.markerBounds.size() == 1);
      ZC_EXPECT(item.defaultType != zc::none);
    }
  }
  ZC_EXPECT(aliases == 1);
  ZC_EXPECT(derivedClasses == 1);
  ZC_EXPECT(errors == 1);
  ZC_EXPECT(protectedStaticFields == 1);
  ZC_EXPECT(variants == 3);
  ZC_EXPECT(associatedTypes == 1);
  const auto* associated =
      findInterfaceSignature(fixture.signatureFacts(), fixture.session, "WithAssociated"_zc);
  ZC_REQUIRE(associated != nullptr);
  ZC_EXPECT(associated->parents.size() == 2);
}

ZC_TEST("SignatureFactsBuilder reports malformed type declarations at their source sites") {
  constexpr auto source = R"zom(class RecoveryOwner {}
alias Unresolved = Missing;
interface Behavior { fn act(this); }
interface Duplicate {
  type Item : Behavior + Behavior;
}
interface MalformedBounds {
  type Dynamic : dyn Behavior;
  type Primitive : i32;
}
enum Invalid { Computed = 1 + 2, }
interface GenericMarker<T> {}
let length: i32 = 0;
class BadBase : typeof length {}
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::TypeNameUnresolved,
      SignatureSourceDiagnostic::DuplicateInterfaceBound,
      SignatureSourceDiagnostic::DynTypeNotAllowedAsBound,
      SignatureSourceDiagnostic::AssociatedTypeBoundNotFound,
      SignatureSourceDiagnostic::EnumDiscriminantSemanticsUnavailable,
      SignatureSourceDiagnostic::GenericMarkerInterfaceNotAllowed,
      SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected), true);
}

ZC_TEST("SignatureFactsBuilder preserves the declaration diagnostic for aliased generic markers") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface WithItem { type Item: Aliased; }
fn constrained<T: Aliased>() -> i32 { return 0; }
interface Behavior { fn run(this); }
struct Value {}
impl Behavior for Value where Value: Aliased {}
alias Aliased = GenericMarker<i32>;
interface GenericMarker<T> {}
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::GenericMarkerInterfaceNotAllowed};
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("SignatureFactsBuilder preserves object safety and associated binding diagnostics") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface GenericMethod { fn method<T>(this); }
interface SelfReturn { fn transform(this) -> Self; }
interface MoveSelf { fn consume(#[zom::param::move] this); }
interface StaticMethod { static fn create(); }
interface GenericAssociated { type Item<T>; }
interface UnsizedParam { fn write(this, bytes: [u8]); }
interface UnsafeChild : GenericMethod {}
interface Collection { type Item; }
alias DynGeneric = dyn GenericMethod;
alias DynSelf = dyn SelfReturn;
alias DynMove = dyn MoveSelf;
alias DynStatic = dyn StaticMethod;
alias DynGenericAssociated = dyn GenericAssociated;
alias DynUnsized = dyn UnsizedParam;
alias DynChild = dyn UnsafeChild;
alias DynMissing = dyn Collection;
alias DynDuplicate = dyn Collection<Item = u8, Item = i32>;
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::DynGenericMethod,
      SignatureSourceDiagnostic::DynSelfReturn,
      SignatureSourceDiagnostic::DynMoveSelf,
      SignatureSourceDiagnostic::DynStaticMethod,
      SignatureSourceDiagnostic::DynGatNotAllowed,
      SignatureSourceDiagnostic::DynUnsizedParameter,
      SignatureSourceDiagnostic::DynSuperNotObjectSafe,
      SignatureSourceDiagnostic::DynUnassociatedType,
      SignatureSourceDiagnostic::DynDuplicateAssociatedTypeBinding,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("SignatureFactsBuilder interns an existential with a bound associated type") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Collection { type Item; }
alias Bytes = dyn Collection<Item = u8>;
)zom"_zc;
  SourceFactsFixture fixture(source);
  zc::Maybe<identity::SemanticTypeId> target;
  for (const auto& signature : fixture.signatureFacts().signatures()) {
    const auto& payload = signature.payload.variant();
    if (payload.is<TypeAliasSignature>()) { target = payload.get<TypeAliasSignature>().target; }
  }
  ZC_REQUIRE(target != zc::none);
  auto lookup = fixture.session.semanticTypes().get(ZC_ASSERT_NONNULL(target));
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::ExistentialTypeData>());
  ZC_EXPECT(data.get<type::semantic::ExistentialTypeData>().associatedBindings.size() == 1);
}

namespace {
const SemanticSignaturePayload& sourceSignaturePayload(const SourceFactsFixture& fixture,
                                                       identity::DefinitionKind kind,
                                                       zc::StringPtr name) {
  const auto definition =
      findInventoryDefinition(fixture.session.boundModule().definitions(), kind, name);
  for (const auto& signature : fixture.signatureFacts().signatures()) {
    if (signature.definition == definition) return signature.payload;
  }
  ZC_FAIL_REQUIRE("missing source signature", name);
}

const TypeAliasSignature& aliasSignature(const SourceFactsFixture& fixture, zc::StringPtr name) {
  const auto& payload =
      sourceSignaturePayload(fixture, identity::DefinitionKind::TypeAlias, name).variant();
  ZC_REQUIRE(payload.is<TypeAliasSignature>());
  return payload.get<TypeAliasSignature>();
}

identity::SemanticTypeId aliasTarget(const SourceFactsFixture& fixture, zc::StringPtr name) {
  return aliasSignature(fixture, name).target;
}

const CallableSignature& sourceCallable(const SourceFactsFixture& fixture, zc::StringPtr name) {
  const auto& payload =
      sourceSignaturePayload(fixture, identity::DefinitionKind::Function, name).variant();
  ZC_REQUIRE(payload.is<CallableSignature>());
  return payload.get<CallableSignature>();
}

zc::Vector<ast::NodeId> localTypeAnnotations(const ast::Tree& tree) {
  zc::Vector<ast::NodeId> annotations;
  for (uint32_t index = 1; index <= tree.nodeCount(); ++index) {
    const ast::NodeId node(index);
    if (!tree.contains(node) || tree.node(node).kind != ast::SyntaxKind::VariableDeclarator) {
      continue;
    }
    const ast::NodeId type(tree.node(node).payload.words[ast::kVariableDeclaratorTyWord]);
    if (type) annotations.add(type);
  }
  return annotations;
}

void expectAliasArityFailure(const SignatureSourceFailureRef& failure, uint64_t expected,
                             uint64_t actual) {
  ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::ExplicitTypeArgumentCountMismatch);
  ZC_REQUIRE(failure.arguments.size() == 2);
  ZC_REQUIRE(failure.arguments[0].variant().is<SignatureCountDisplayArg>());
  ZC_REQUIRE(failure.arguments[1].variant().is<SignatureCountDisplayArg>());
  ZC_EXPECT(failure.arguments[0].variant().get<SignatureCountDisplayArg>().count == expected);
  ZC_EXPECT(failure.arguments[1].variant().get<SignatureCountDisplayArg>().count == actual);
}

const type::semantic::ExistentialTypeData& existentialType(const SourceFactsFixture& fixture,
                                                           identity::SemanticTypeId type) {
  const auto lookup = fixture.session.semanticTypes().get(type);
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::ExistentialTypeData>());
  return data.get<type::semantic::ExistentialTypeData>();
}

zc::Vector<identity::DefId> markerPairInCanonicalOrder(const SourceFactsFixture& fixture,
                                                       identity::DefId first,
                                                       identity::DefId second) {
  const auto& identities = fixture.session.identityAuthority();
  const auto firstKey = ZC_REQUIRE_NONNULL(identities.definition(first)).key().encode();
  const auto secondKey = ZC_REQUIRE_NONNULL(identities.definition(second)).key().encode();
  const bool firstIsLower = lessBytes(firstKey.asPtr(), secondKey.asPtr());
  zc::Vector<identity::DefId> markers;
  markers.add(firstIsLower ? first : second);
  markers.add(firstIsLower ? second : first);
  return markers;
}
}  // namespace

ZC_TEST("SignatureFactsBuilder publishes and transparently instantiates generic aliases") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Marker {}
struct Box<T> {}
alias Bounded<T: Marker> = T;
alias Pair<T> = (T, T);
alias Swap<A, B> = (B, A);
alias Dependent<A = i32, B = A, C = (A, B)> = (C, B);
alias Inner<T> = fn(Box<T>) -> (T | bool, T?, T & bool, T[], [T], [T; 3], &T, *const T,
                                { element: T });
alias Outer<T> = Inner<T>;
fn expanded(tuple: Pair<i32>, nested: Swap<Swap<u8, bool>, i32>, defaults: Dependent,
            overridden: Dependent<u8, bool>, chained: Outer<u8>) {}
fn canonical(tuple: (i32, i32), nested: (i32, (bool, u8)), defaults: ((i32, i32), i32),
             overridden: ((u8, bool), bool),
             chained: fn(Box<u8>) -> (u8 | bool, u8 | null, u8 & bool, u8[], [u8], [u8; 3],
                                      &u8, *const u8, { element: u8 })) {}
fn genericCaller<A, B>(swapped: Swap<B, A>, canonical: (A, B)) {}
)zom"_zc;
  SourceFactsFixture fixture(source);
  const auto& expanded = sourceCallable(fixture, "expanded"_zc).parameters;
  const auto& canonical = sourceCallable(fixture, "canonical"_zc).parameters;
  ZC_REQUIRE(expanded.size() == 5 && canonical.size() == expanded.size());
  for (size_t index = 0; index < expanded.size(); ++index) {
    ZC_EXPECT(expanded[index].type == canonical[index].type, expanded[index].label.text());
  }
  const auto& caller = sourceCallable(fixture, "genericCaller"_zc);
  ZC_REQUIRE(caller.parameters.size() == 2);
  ZC_EXPECT(caller.parameters[0].type == caller.parameters[1].type);

  const auto& bounded = aliasSignature(fixture, "Bounded"_zc).genericParameters;
  ZC_REQUIRE(bounded.size() == 1);
  ZC_REQUIRE(bounded[0].markerBounds.size() == 1);
  const auto marker = findInventoryDefinition(fixture.session.boundModule().definitions(),
                                              identity::DefinitionKind::Interface, "Marker"_zc);
  ZC_EXPECT(bounded[0].markerBounds[0] == marker);
  const auto& parameters = aliasSignature(fixture, "Dependent"_zc).genericParameters;
  ZC_REQUIRE(parameters.size() == 3);
  for (size_t index = 0; index < parameters.size(); ++index) {
    ZC_EXPECT(parameters[index].index == index);
    ZC_EXPECT(parameters[index].defaultType != zc::none);
  }
  const auto lookup =
      fixture.session.semanticTypes().get(ZC_REQUIRE_NONNULL(parameters[1].defaultType));
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::TypeParameterTypeData>());
  ZC_EXPECT(data.get<type::semantic::TypeParameterTypeData>().parameter == parameters[0].parameter);
}

ZC_TEST("SignatureFactsBuilder normalizes generic alias targets in impl head patterns") {
  constexpr auto declarations = R"zom(class RecoveryOwner {}
interface Iterator { type Item; }
interface Marker {}
interface Use<T> { type Output; }
struct Holder {}
alias Erased<T> = dyn Iterator<Item = T> + Marker;
)zom"_zc;
  SourceFactsFixture expanded(
      zc::str(declarations, "impl Use<Erased<i32>> for Holder { type Output = i32; }\n"_zc));
  SourceFactsFixture canonical(zc::str(
      declarations,
      "impl Use<dyn Iterator<Item = i32> + Marker> for Holder { type Output = i32; }\n"_zc));
  const auto expandedHeads = expanded.signatureFacts().implHeads();
  const auto canonicalHeads = canonical.signatureFacts().implHeads();
  ZC_REQUIRE(expandedHeads.size() == 1 && canonicalHeads.size() == 1);
  ZC_EXPECT(expandedHeads[0].pattern.bytes() == canonicalHeads[0].pattern.bytes());
}

ZC_TEST("SignatureFactsBuilder canonicalizes union, intersection and optional alias uses") {
  constexpr auto source = R"zom(class RecoveryOwner {}
alias Choice<T> = T | bool;
alias Both<T> = T & bool;
fn expanded(choice: Choice<u8> | str, both: Both<u8> & str,
            optional: Choice<u8>?, nested: Choice<u8>? | str, reduced: Choice<bool>) {}
fn canonical(choice: u8 | bool | str, both: u8 & bool & str,
             optional: u8 | bool | null, nested: u8 | bool | null | str, reduced: bool) {}
)zom"_zc;
  SourceFactsFixture fixture(source);
  const auto& expanded = sourceCallable(fixture, "expanded"_zc).parameters;
  const auto& canonical = sourceCallable(fixture, "canonical"_zc).parameters;
  ZC_REQUIRE(expanded.size() == 5 && canonical.size() == expanded.size());
  for (size_t index = 0; index < expanded.size(); ++index) {
    ZC_EXPECT(expanded[index].type == canonical[index].type, expanded[index].label.text());
  }
}

ZC_TEST("resolveSourceType expands aliases in lexical body scope and validates arity") {
  constexpr auto source = R"zom(class RecoveryOwner {}
alias Pair<A, B = A> = (A, B);
alias Middle<A = i32, B> = (A, B);
fn body<T>(value: (T, T)) {
    let expanded: Pair<T> = value;
    let canonical: (T, T) = value;
    let missing: Pair = value;
    let excess: Pair<T, i32, u8> = value;
    let missingAfterDefault: Middle<i32> = value;
}
)zom"_zc;
  SourceFactsFixture fixture(source);
  auto& session = fixture.session;
  const auto& bound = session.boundModule();
  const auto annotations = localTypeAnnotations(bound.tree());
  ZC_REQUIRE(annotations.size() == 5);
  const auto& parameters = sourceCallable(fixture, "body"_zc).parameters;
  ZC_REQUIRE(parameters.size() == 1);
  for (size_t index = 0; index < 2; ++index) {
    const auto resolved = resolveSourceType(bound, session.identityAuthority(),
                                            session.semanticTypes(), annotations[index]);
    ZC_EXPECT(resolved.failures.empty());
    ZC_EXPECT(ZC_REQUIRE_NONNULL(resolved.type) == parameters[0].type);
  }
  const uint64_t expectedCounts[] = {1, 2, 2};
  const uint64_t actualCounts[] = {0, 3, 1};
  for (size_t index = 0; index < zc::arrayPtr(expectedCounts).size(); ++index) {
    const auto syntax = annotations[index + 2];
    const auto resolved =
        resolveSourceType(bound, session.identityAuthority(), session.semanticTypes(), syntax);
    ZC_EXPECT(resolved.type == zc::none);
    ZC_REQUIRE(resolved.failures.size() == 1);
    ZC_EXPECT(resolved.failures[0].primaryNode == syntax);
    expectAliasArityFailure(resolved.failures[0], expectedCounts[index], actualCounts[index]);
  }
}

ZC_TEST("SignatureFactsBuilder validates alias arity in signatures") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
alias Pair<A, B = A> = (A, B);
alias Middle<A = i32, B> = (A, B);
fn missing(value: Pair) {}
fn excess(value: Pair<i32, bool, u8>) {}
fn missingAfterDefault(value: Middle<i32>) {}
)zom"_zc);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 3);
  expectAliasArityFailure(failures[0], 1, 0);
  expectAliasArityFailure(failures[1], 2, 3);
  expectAliasArityFailure(failures[2], 2, 1);
}

ZC_TEST("SignatureFactsBuilder limits alias defaults to preceding type parameters") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
alias Forward<T = U, U = i32> = T;
alias SelfDefault<T = T> = T;
)zom"_zc);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  const zc::StringPtr expectedNames[] = {"U"_zc, "T"_zc};
  ZC_REQUIRE(failures.size() == zc::arrayPtr(expectedNames).size());
  for (size_t index = 0; index < failures.size(); ++index) {
    const auto& failure = failures[index];
    ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::TypeNameUnresolved);
    ZC_REQUIRE(failure.arguments.size() == 1);
    const auto& argument = failure.arguments[0].variant();
    ZC_REQUIRE(argument.is<SignatureIdentifierDisplayArg>());
    ZC_EXPECT(argument.get<SignatureIdentifierDisplayArg>().identifier.text() ==
              expectedNames[index]);
  }
}

ZC_TEST("SignatureFactsBuilder anchors direct, mutual, generic and default cycles at aliases") {
  constexpr auto source = R"zom(class RecoveryOwner {}
alias Direct = Direct;
alias Left = Right;
alias Right = Left;
alias Generic<T> = Generic<T>;
alias ViaDefault<T = ViaDefault> = T;
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  const zc::StringPtr declarations[] = {"alias Direct"_zc, "alias Left"_zc, "alias Right"_zc,
                                        "alias Generic"_zc, "alias ViaDefault"_zc};
  ZC_REQUIRE(failures.size() == zc::arrayPtr(declarations).size());
  for (size_t index = 0; index < failures.size(); ++index) {
    ZC_EXPECT(failures[index].diagnostic == SignatureSourceDiagnostic::RecursiveTypeAliasCycle);
    ZC_EXPECT(failures[index].primarySpan.byteStart() ==
              ZC_REQUIRE_NONNULL(source.find(declarations[index])));
    ZC_EXPECT(failures[index].arguments.empty());
  }
}

ZC_TEST("SignatureFactsBuilder normalizes generic defaulted and chained dyn principal aliases") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Behavior<A, B> { fn act(this); }
alias Direct<A, B = A> = Behavior<A, B>;
alias Chain<T = i32> = Direct<T>;
alias Canonical = dyn Behavior<i32, i32>;
alias Defaulted = dyn Chain;
alias Overridden = dyn Direct<i32, bool>;
alias CanonicalOverride = dyn Behavior<i32, bool>;
)zom"_zc;
  SourceFactsFixture fixture(source);
  ZC_EXPECT(aliasTarget(fixture, "Defaulted"_zc) == aliasTarget(fixture, "Canonical"_zc));
  ZC_EXPECT(aliasTarget(fixture, "Overridden"_zc) == aliasTarget(fixture, "CanonicalOverride"_zc));
  ZC_EXPECT(aliasTarget(fixture, "Overridden"_zc) != aliasTarget(fixture, "Defaulted"_zc));
}

ZC_TEST("SignatureFactsBuilder rejects aliases with non-interface dyn principals") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Behavior { fn act(this); }
alias Number = i32;
alias Existing = dyn Behavior;
fn badNumber(value: dyn Number) {}
fn badExistential(value: dyn Existing) {}
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 2);
  for (const auto& failure : failures) {
    ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::DynPrincipalNotInterface);
    ZC_REQUIRE(failure.arguments.size() == 1);
    ZC_EXPECT(failure.arguments[0].variant().is<SignatureDefinitionDisplayArg>());
  }
}

ZC_TEST("SignatureFactsBuilder preserves dyn principal and marker alias arity failures") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Principal<T> { fn act(this); }
interface Marker {}
alias PrincipalAlias<T> = Principal<T>;
alias MarkerAlias<T> = Marker;
alias BadInterface = dyn Principal;
alias BadPrincipal = dyn PrincipalAlias;
alias BadMarker = dyn Principal<i32> + MarkerAlias;
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 3);
  for (const auto& failure : failures) { expectAliasArityFailure(failure, 1, 0); }
}

ZC_TEST("resolveSourceType keeps alias cycles specific to the dyn principal or marker") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Principal { fn act(this); }
alias First = Second;
alias Second = First;
alias BadPrincipal = dyn First;
alias BadMarker = dyn Principal + First;
)zom"_zc;
  tests::checker_fixture::CheckerAuthoritySession session(source);
  const auto& module = session.boundModule();
  const auto& inventory = module.definitions();
  const auto& tree = module.tree();
  const zc::StringPtr aliases[] = {"BadPrincipal"_zc, "BadMarker"_zc};
  for (const auto alias : aliases) {
    const auto definition =
        findInventoryDefinition(inventory, identity::DefinitionKind::TypeAlias, alias);
    const auto& entry = inventory.definitions()[ZC_REQUIRE_NONNULL(inventory.indexOf(definition))];
    const ast::NodeId node(tree.node(entry.node).payload.words[ast::kAliasDeclTargetWord]);
    const auto result =
        resolveSourceType(module, session.identityAuthority(), session.semanticTypes(), node);
    ZC_EXPECT(result.type == zc::none);
    ZC_REQUIRE(result.failures.size() == 1);
    ZC_EXPECT(result.failures[0].diagnostic == SignatureSourceDiagnostic::RecursiveTypeAliasCycle);
  }
}

ZC_TEST("SignatureFactsBuilder normalizes aliases through the dyn super-interface closure") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Unsafe<T> { fn method<U>(this); }
alias UnsafeAlias<T> = Unsafe<T>;
interface Middle<T> : UnsafeAlias<T> {}
interface Child<T> : Middle<T> {}
alias Principal<T = i32> = Child<T>;
alias Erased = dyn Principal;
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::DynSuperNotObjectSafe};
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("SignatureFactsBuilder preserves and canonicalizes dyn marker sets") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface I { fn f(this); }
interface M1 {}
interface M2 : M1 {}
alias MarkerAlias<T = i32> = M1;
alias MarkerChain = MarkerAlias;
alias Plain = dyn I;
alias Single = dyn I + M1;
alias Qualified = dyn I + app::M1;
alias Aliased = dyn I + MarkerChain;
alias Forward = dyn I + M1 + M2;
alias Reverse = dyn I + M2 + M1;
)zom"_zc;
  SourceFactsFixture fixture(source);
  const auto& inventory = fixture.session.boundModule().definitions();
  const auto marker1 =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "M1"_zc);
  const auto marker2 =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "M2"_zc);
  const auto plain = aliasTarget(fixture, "Plain"_zc);
  const auto single = aliasTarget(fixture, "Single"_zc);
  const auto forward = aliasTarget(fixture, "Forward"_zc);
  ZC_EXPECT(single != plain);
  ZC_EXPECT(forward != single);
  ZC_EXPECT(aliasTarget(fixture, "Qualified"_zc) == single);
  ZC_EXPECT(aliasTarget(fixture, "Aliased"_zc) == single);
  ZC_EXPECT(aliasTarget(fixture, "Reverse"_zc) == forward);
  const identity::DefId oneMarker[] = {marker1};
  const auto twoMarkers = markerPairInCanonicalOrder(fixture, marker1, marker2);
  ZC_EXPECT(existentialType(fixture, single).markers.asPtr() == zc::arrayPtr(oneMarker));
  ZC_EXPECT(existentialType(fixture, forward).markers.asPtr() == twoMarkers.asPtr());
}

ZC_TEST("SignatureFactsBuilder encodes dyn markers beside associated types in impl patterns") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Iterator { type Item; }
interface M1 {}
interface M2 {}
interface Use<T> { type Output; }
struct Holder {}
alias Principal = Iterator;
alias Marker = M2;
alias Erased = dyn Iterator<Item = i32> + M2 + M1;
impl Use<dyn Principal<Item = i32> + Marker + M1> for Holder {
    type Output = i32;
}
)zom"_zc;
  SourceFactsFixture fixture(source);
  const auto& inventory = fixture.session.boundModule().definitions();
  const auto principal =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "Iterator"_zc);
  const auto item =
      findInventoryDefinition(inventory, identity::DefinitionKind::AssociatedType, "Item"_zc);
  const auto marker1 =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "M1"_zc);
  const auto marker2 =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "M2"_zc);
  const auto use =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "Use"_zc);
  const auto holder =
      findInventoryDefinition(inventory, identity::DefinitionKind::Struct, "Holder"_zc);
  const auto& existential = existentialType(fixture, aliasTarget(fixture, "Erased"_zc));
  ZC_EXPECT(existential.principal.definition == principal);
  auto expectedMarkers = markerPairInCanonicalOrder(fixture, marker1, marker2);
  ZC_EXPECT(existential.markers.asPtr() == expectedMarkers.asPtr());
  ZC_REQUIRE(existential.associatedBindings.size() == 1);
  ZC_EXPECT(existential.associatedBindings[0].associated == item);
  const auto element = fixture.session.semanticTypes().get(existential.associatedBindings[0].type);
  ZC_REQUIRE(element.is<type::SemanticTypeLookup>());
  const auto& elementData = element.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(elementData.is<type::semantic::PrimitiveTypeData>());
  ZC_EXPECT(elementData.get<type::semantic::PrimitiveTypeData>().kind == PrimitiveKind::I32);

  zc::Vector<PatternAssociatedTypeBinding> bindings;
  bindings.add(PatternAssociatedTypeBinding{item, TypeKeyPattern::primitive(PrimitiveKind::I32)});
  zc::Vector<TypeKeyPattern> arguments;
  arguments.add(TypeKeyPattern::existential(
      {PatternExistentialInterface{principal, {}}, {}, zc::mv(expectedMarkers), zc::mv(bindings)}));
  const auto expectedPattern = SignatureFactsCanonicalCodec::makeImplPatternKey(
      ImplPattern{PatternInterfaceInstantiation{use, zc::mv(arguments)},
                  TypeKeyPattern::nominal(holder, {})},
      fixture.session.identityAuthority());
  ZC_REQUIRE(expectedPattern != zc::none);
  const auto heads = fixture.signatureFacts().implHeads();
  ZC_REQUIRE(heads.size() == 1);
  ZC_EXPECT(heads[0].pattern.bytes() == ZC_REQUIRE_NONNULL(expectedPattern).bytes());
}

ZC_TEST("SignatureFactsBuilder diagnoses all invalid entries in one dyn marker list") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface I { fn f(this); }
interface M {}
struct NotInterface {}
interface Behavior { fn f(this); }
interface InheritedBehavior : Behavior {}
interface Generic<T> { fn f(this); }
alias MarkerAlias = M;
alias NumberAlias = i32;
alias BehaviorAlias = Behavior;
alias GenericAlias = Generic<i32>;
alias Broken = dyn I + M + Missing + NotInterface + Behavior + InheritedBehavior + Generic
    + NumberAlias + BehaviorAlias + GenericAlias + MarkerAlias + M + app::M;
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::TypeNameUnresolved,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
      SignatureSourceDiagnostic::DuplicateInterfaceBound,
      SignatureSourceDiagnostic::DuplicateInterfaceBound,
      SignatureSourceDiagnostic::DuplicateInterfaceBound,
  };
  ZC_REQUIRE(failures.size() == zc::arrayPtr(expected).size());
  for (size_t index = 0; index < failures.size(); ++index) {
    const auto& failure = failures[index];
    ZC_EXPECT(failure.diagnostic == expected[index]);
    ZC_EXPECT(static_cast<bool>(failure.primaryNode));
    ZC_REQUIRE(failure.arguments.size() == 1);
    const auto& argument = failure.arguments[0].variant();
    if (failure.diagnostic == SignatureSourceDiagnostic::TypeNameUnresolved) {
      ZC_REQUIRE(argument.is<SignatureIdentifierDisplayArg>());
      ZC_EXPECT(argument.get<SignatureIdentifierDisplayArg>().identifier.text() == "Missing"_zc);
    } else {
      ZC_EXPECT(argument.is<SignatureDefinitionDisplayArg>());
    }
  }
}

ZC_TEST("SignatureFactsBuilder rejects a generic marker shape in a dyn marker list") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface I { fn f(this); }
interface GenericMarker<T> {}
alias Broken = dyn I + GenericMarker;
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::GenericMarkerInterfaceNotAllowed,
      SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("resolveSourceType checks authorized marker inheritance without signature facts") {
  constexpr auto source = R"zom(import core::marker::{Copy};
class RecoveryOwner {}
interface I { fn f(this); }
interface Root {}
interface Left : Root {}
interface Right : Root {}
alias RightAlias = Right;
interface Diamond : Left + RightAlias {}
interface Behavior { fn f(this); }
interface InheritedBehavior : Behavior {}
interface Generic<T> {}
interface CycleA : CycleB {}
interface CycleB : CycleA {}
interface SelfCycle : SelfCycle {}
interface NonLocal : Copy {}
alias Valid = dyn I + Diamond;
alias BadBehavior = dyn I + InheritedBehavior;
alias BadGeneric = dyn I + Generic;
alias BadCycle = dyn I + CycleA;
alias BadSelfCycle = dyn I + SelfCycle;
alias GoodNonLocal = dyn I + NonLocal;
)zom"_zc;
  tests::checker_fixture::CheckerAuthoritySession session(source);
  const auto& bound = session.boundModule();
  const auto resolveAlias = [&](zc::StringPtr name) {
    const auto alias =
        findInventoryDefinition(bound.definitions(), identity::DefinitionKind::TypeAlias, name);
    const auto index = bound.definitions().indexOf(alias);
    const auto& entry = bound.definitions().definitions()[ZC_REQUIRE_NONNULL(index)];
    const auto& syntax = bound.tree().node(entry.node);
    ZC_REQUIRE(syntax.kind == ast::SyntaxKind::AliasDecl);
    const ast::NodeId target(syntax.payload.words[ast::kAliasDeclTargetWord]);
    return resolveSourceType(bound, session.identityAuthority(), session.semanticTypes(), target);
  };
  const auto valid = resolveAlias("Valid"_zc);
  ZC_EXPECT(valid.type != zc::none);
  ZC_EXPECT(valid.failures.empty());
  const auto nonLocal = resolveAlias("GoodNonLocal"_zc);
  ZC_EXPECT(nonLocal.type != zc::none);
  ZC_EXPECT(nonLocal.failures.empty());
  const zc::StringPtr rejected[] = {"BadBehavior"_zc, "BadGeneric"_zc, "BadCycle"_zc,
                                    "BadSelfCycle"_zc};
  for (const auto name : rejected) {
    const auto result = resolveAlias(name);
    ZC_EXPECT(result.type == zc::none);
    ZC_REQUIRE(result.failures.size() == 1);
    ZC_EXPECT(
        result.failures[0].diagnostic == SignatureSourceDiagnostic::DynMarkerNotMarkerInterface,
        name);
  }
}

ZC_TEST("SignatureFactsBuilder publishes distinct behavior and marker impl constraints") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface HasValue { fn value(this) -> i32; }
interface Valid { fn valid(this) -> bool; }
interface Marker {}
struct Plain {}
unsafe impl HasValue for Plain where Plain: Valid, Plain: Marker {}
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<VerifiedSignatureFacts>());
  const auto heads = result.get<VerifiedSignatureFacts>().implHeads();
  ZC_REQUIRE(heads.size() == 1);
  ZC_EXPECT(heads[0].safety == ImplSafety::UnsafeAssertion);
  ZC_REQUIRE(heads[0].whereConstraints.size() == 2);
  size_t implementsCount = 0;
  size_t markerCount = 0;
  for (const auto& constraint : heads[0].whereConstraints) {
    if (constraint.variant().is<ImplementsConstraint>()) {
      ++implementsCount;
      ZC_EXPECT(constraint.variant().get<ImplementsConstraint>().subject == heads[0].selfType);
    }
    if (constraint.variant().is<MarkerConstraint>()) {
      ++markerCount;
      const auto& marker = constraint.variant().get<MarkerConstraint>();
      ZC_EXPECT(marker.subject == heads[0].selfType);
      ZC_EXPECT(marker.polarity == Polarity::Positive);
    }
  }
  ZC_EXPECT(implementsCount == 1);
  ZC_EXPECT(markerCount == 1);
}

ZC_TEST("SignatureFactsBuilder keeps impl predicate and marker shape failures on the source rail") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Behavior { fn action(this); }
interface Marker {}
struct Plain {}
impl<T> Behavior for Plain where Plain: i32 {}
impl Marker for Plain {}
impl Behavior for Plain;
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::PrimitiveTypeBoundUnsupported,
      SignatureSourceDiagnostic::MarkerInterfaceRequiresBodylessImpl,
      SignatureSourceDiagnostic::BehaviorInterfaceRequiresImplBody,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("SignatureFactsBuilder publishes one interface identity for alias bounds and impls") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Behavior<T, U> { type Item; }
interface Marker {}
alias Direct<T, U = T> = Behavior<T, U>;
alias Chain<T = i32> = Direct<T>;
alias Mark<T = i32> = Marker;
interface Child<X> : Chain<X> {}
interface ChildMarker : Mark {}
interface Associated { type Output: Chain + Mark; }
struct Positive {}
struct Negative {}
fn constrained<T: Chain + Mark>() -> i32 { return 0; }
impl Chain for Positive where Positive: Mark { type Item = i32; }
unsafe impl Mark for Positive;
impl !Mark for Negative;
)zom"_zc;
  SourceFactsFixture fixture(source);
  const auto& inventory = fixture.session.boundModule().definitions();
  const auto behavior =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "Behavior"_zc);
  const auto marker =
      findInventoryDefinition(inventory, identity::DefinitionKind::Interface, "Marker"_zc);
  const auto& callable = sourceCallable(fixture, "constrained"_zc);
  ZC_REQUIRE(callable.genericParameters.size() == 1);
  const auto& generic = callable.genericParameters[0];
  ZC_REQUIRE(generic.bounds.size() == 1);
  ZC_EXPECT(generic.bounds[0].interface == behavior);
  ZC_REQUIRE(generic.bounds[0].arguments.size() == 2);
  ZC_EXPECT(generic.bounds[0].arguments[0] == generic.bounds[0].arguments[1]);
  ZC_REQUIRE(generic.markerBounds.size() == 1);
  ZC_EXPECT(generic.markerBounds[0] == marker);

  const auto& output =
      sourceSignaturePayload(fixture, identity::DefinitionKind::AssociatedType, "Output"_zc)
          .variant()
          .get<AssociatedTypeSignature>();
  ZC_REQUIRE(output.bounds.size() == 1);
  ZC_EXPECT(output.bounds[0].interface == behavior);
  ZC_EXPECT(output.bounds[0].arguments.asPtr() == generic.bounds[0].arguments.asPtr());
  ZC_REQUIRE(output.markerBounds.size() == 1);
  ZC_EXPECT(output.markerBounds[0] == marker);

  const auto& child =
      sourceSignaturePayload(fixture, identity::DefinitionKind::Interface, "Child"_zc)
          .variant()
          .get<InterfaceSignature>();
  ZC_REQUIRE(child.parents.size() == 1);
  ZC_EXPECT(child.parents[0].interface == behavior);
  ZC_REQUIRE(child.parents[0].arguments.size() == 2);
  ZC_EXPECT(child.parents[0].arguments[0] == child.parents[0].arguments[1]);
  const auto& childMarker =
      sourceSignaturePayload(fixture, identity::DefinitionKind::Interface, "ChildMarker"_zc)
          .variant()
          .get<InterfaceSignature>();
  ZC_EXPECT(childMarker.markerOnly);

  const auto heads = fixture.signatureFacts().implHeads();
  ZC_REQUIRE(heads.size() == 1);
  const auto positive =
      findInventoryDefinition(inventory, identity::DefinitionKind::Struct, "Positive"_zc);
  zc::Vector<TypeKeyPattern> arguments;
  arguments.add(TypeKeyPattern::primitive(PrimitiveKind::I32));
  arguments.add(TypeKeyPattern::primitive(PrimitiveKind::I32));
  const auto pattern = SignatureFactsCanonicalCodec::makeImplPatternKey(
      ImplPattern{PatternInterfaceInstantiation{behavior, zc::mv(arguments)},
                  TypeKeyPattern::nominal(positive, {})},
      fixture.session.identityAuthority());
  ZC_EXPECT(heads[0].pattern.bytes() == ZC_REQUIRE_NONNULL(pattern).bytes());
  ZC_REQUIRE(heads[0].whereConstraints.size() == 1);
  const auto& constraint = heads[0].whereConstraints[0].variant();
  ZC_REQUIRE(constraint.is<MarkerConstraint>());
  ZC_EXPECT(constraint.get<MarkerConstraint>().marker == marker);

  bool hasPositive = false;
  bool hasNegative = false;
  for (const auto& fact : fixture.signatureFacts().markerFacts()) {
    if (fact.key.marker != marker) continue;
    hasPositive |= fact.polarity == Polarity::Positive;
    hasNegative |= fact.polarity == Polarity::Negative;
  }
  ZC_EXPECT(hasPositive);
  ZC_EXPECT(hasNegative);
}

ZC_TEST("SignatureFactsBuilder diagnoses interface aliases by their use position") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface I<T> { fn act(this); }
interface PlainBehavior { fn act(this); }
alias Number = i32;
alias Tuple = (i32, bool);
alias Behavior = I<i32>;
alias Erased = dyn Behavior;
alias Plain = PlainBehavior;
struct Subject {}
fn badGeneric<T: Tuple>() {}
fn duplicate<T: I<i32> + Behavior>() {}
interface BadAssociated { type Item: Number; }
interface BadDyn { type Item: Erased; }
interface BadArgument { type Item: I<Unknown>; }
unsafe impl Plain for Subject;
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::GenericBoundNotInterface,
      SignatureSourceDiagnostic::DuplicateInterfaceBound,
      SignatureSourceDiagnostic::AssociatedTypeBoundNotInterface,
      SignatureSourceDiagnostic::DynTypeNotAllowedAsBound,
      SignatureSourceDiagnostic::TypeNameUnresolved,
      SignatureSourceDiagnostic::BehaviorInterfaceRequiresImplBody,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

ZC_TEST("SignatureFactsBuilder rejects an explicit marker impl for an authorized builtin") {
  constexpr auto source = R"zom(class RecoveryOwner {}
import core::marker::{Copy};
unsafe impl Copy for i32;
impl !Copy for *const i32;
unsafe impl Copy for *mut i32;
impl !Copy for &i32;
unsafe impl Copy for fn(i32) -> bool;
impl !Copy for (i32, *const i32);
impl !Copy for i32 | bool;
unsafe impl Copy for [(u8, i32); 3];
alias Point = { x: i32, y: *mut i32 };
impl !Copy for Point;
)zom"_zc;
  auto result = buildSignatures(source, true);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 9);
  for (const auto& failure : failures) {
    ZC_EXPECT(failure.diagnostic ==
              SignatureSourceDiagnostic::ExplicitImplConflictsWithBuiltinMarker);
  }
}

ZC_TEST("Builtin evidence follows marker identity and reference mutability") {
  auto local = buildSignatures(R"zom(class RecoveryOwner {}
interface Copy {}
unsafe impl Copy for *const i32;
impl !Copy for &i32;
)zom"_zc,
                               true);
  ZC_REQUIRE(local.is<VerifiedSignatureFacts>());
  ZC_EXPECT(local.get<VerifiedSignatureFacts>().markerFacts().size() == 2);

  // Chapter 22.2: a foreign marker makes the fact local only through a local
  // nominal outer head. Four distinct local nominals therefore publish four
  // explicit facts under the explicit-only marker policy.
  auto explicitOnly = buildSignatures(R"zom(class RecoveryOwner {}
import core::marker::{Copy};
struct First { value: i32 }
struct Second { value: i32 }
struct Third { value: i32 }
struct Fourth { value: i32 }
impl !Copy for First;
impl !Copy for Second;
unsafe impl Copy for Third;
unsafe impl Copy for Fourth;
)zom"_zc,
                                      true);
  ZC_REQUIRE(explicitOnly.is<VerifiedSignatureFacts>());
  ZC_EXPECT(explicitOnly.get<VerifiedSignatureFacts>().markerFacts().size() == 4);

  // Reference, tuple, and object outer heads contribute no locality even when
  // they nest a local type, so a foreign marker is an orphan for each.
  auto structural = buildSignatures(R"zom(class RecoveryOwner {}
import core::marker::{Copy};
struct User { value: i32 }
impl !Copy for &mut i32;
unsafe impl Copy for (User, i32);
alias WithUser = { x: i32, y: User };
unsafe impl Copy for WithUser;
)zom"_zc,
                                    true);
  ZC_REQUIRE(structural.is<SignatureFactsSourceRejected>());
  const auto& failures = structural.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 3);
  for (const auto& failure : failures) {
    ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::OrphanImpl);
  }
}

ZC_TEST(
    "SignatureFactsBuilder suppresses impl facts for an interface with an invalid generic bound") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Invalid<T: i32> { type Item; }
struct Plain {}
impl Invalid<i32> for Plain {}
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::PrimitiveTypeBoundUnsupported,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected));
}

}  // namespace
}  // namespace zomlang::compiler::checker::signature
