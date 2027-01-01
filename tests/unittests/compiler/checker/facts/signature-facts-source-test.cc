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
#include "compiler/basic/crypto/sha256.h"
#include "compiler/checker/admission/surface-admission.h"
#include "compiler/checker/facts/signature-facts.h"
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

namespace {
constexpr zc::StringPtr kBehaviorCycleSource = R"zom(class RecoveryOwner {}
interface CycleA : CycleB {
    fn a(this);
}

interface CycleB : CycleA {}
)zom"_zc;

constexpr zc::StringPtr kSelfCycleSource = R"zom(class RecoveryOwner {}
interface SelfI : SelfI {
    fn f(this);
}
)zom"_zc;

// Drives only the marker-shape inventory over a source and reports whether it
// published a verified inventory. Acyclic sources publish; a parent cycle must
// be rejected regardless of whether the cycle carries a behavior member.
bool markerShapeInventoryPublishes(zc::StringPtr sourceText) {
  tests::checker_fixture::CheckerAuthoritySession session(sourceText);
  const auto& identities = session.identityAuthority();
  zc::Vector<ownership::AdmittedBoundModule> admitted(identities.modules().size());
  zc::Vector<MarkerShapeModuleInput> shapeInputs(identities.modules().size());
  for (size_t index = 0; index < identities.modules().size(); ++index) {
    auto admission =
        ownership::SurfaceAdmissionBuilder::admit(identities.modules()[index].retain());
    ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
    admitted.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
    shapeInputs.add(MarkerShapeModuleInput{admitted.back()});
  }
  auto result =
      MarkerShapeInventoryBuilder::build(session.semanticContext(), identities.fingerprint(),
                                         session.module(), shapeInputs.asPtr(), identities);
  return result.is<VerifiedMarkerShapeInventory>();
}

ZC_TEST("SignatureFactsBuilder orders compound union patterns by their own canonical keys") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
interface ArraySet<T> {
    type Output;
}
struct ArrayReceiver {}
impl ArraySet<[i32] | [bool]> for ArrayReceiver {
    type Output = i32;
}
)zom"_zc);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

constexpr zc::StringPtr kUnknownAssociatedBindingSource = R"zom(class RecoveryOwner {}
interface I {
    fn f(this);
}

let x: dyn I<Bogus = i32>;
)zom"_zc;

constexpr zc::StringPtr kInheritedAssociatedBindingSource = R"zom(class RecoveryOwner {}
interface Iterator {
    type Item;
}

interface Child : Iterator {}

let child: dyn Child<Item = u8>;
)zom"_zc;

constexpr zc::StringPtr kUnknownBindingParameterSource = R"zom(class RecoveryOwner {}
interface I {
    fn f(this);
}

fn g(x: dyn I<Bogus = i32>) -> i32 {
    return 1;
}
)zom"_zc;

constexpr zc::StringPtr kNonInterfacePrincipalSource = R"zom(class RecoveryOwner {}
struct NotAnInterface {
    value: u8,
}

let x: dyn NotAnInterface;
)zom"_zc;
// Drives InterfaceHeritageValidator over one user module and returns the
// source failures (asserting the invariant arm is not taken).
zc::Vector<SignatureSourceFailureRef> validateHeritage(zc::StringPtr sourceText) {
  tests::checker_fixture::CheckerAuthoritySession session(sourceText);
  auto result =
      InterfaceHeritageValidator::validate(session.boundModule(), session.identityAuthority());
  ZC_REQUIRE(result.is<ValidatedInterfaceHeritage>());
  return zc::mv(result.get<ValidatedInterfaceHeritage>().failures);
}

constexpr zc::StringPtr kHeritageUndefinedSource = R"zom(class RecoveryOwner {}
interface Child : Missing {}
)zom"_zc;

constexpr zc::StringPtr kHeritageNonInterfaceSource = R"zom(class RecoveryOwner {}
struct Parent {
    value: u8,
}
interface Child : Parent {}
)zom"_zc;

constexpr zc::StringPtr kHeritageDuplicateSource = R"zom(class RecoveryOwner {}
interface Base {}
interface Child : Base + Base {}
)zom"_zc;

constexpr zc::StringPtr kHeritageTypeParameterSource = R"zom(class RecoveryOwner {}
interface Child<T> : T {}
)zom"_zc;

constexpr zc::StringPtr kHeritageValidChainSource = R"zom(class RecoveryOwner {}
interface A {}
interface B : A {}
interface C : B {}
)zom"_zc;

// An interface-parent cycle must not be classified and published. The readiness
// fixpoint pre-classifies member-bearing interfaces as Behavior and skips them,
// so the marker builder still rejects through the heritage source rail (4115)
// for both a two-node cycle that carries a member and a self-inheriting
// interface.
ZC_TEST("MarkerShapeInventoryBuilder rejects a behavior-bearing inheritance cycle") {
  const auto behaviorFailures = validateHeritage(kBehaviorCycleSource);
  ZC_REQUIRE(behaviorFailures.size() >= 1);
  ZC_EXPECT(behaviorFailures[0].diagnostic == SignatureSourceDiagnostic::HeritageCycle);
  const auto selfFailures = validateHeritage(kSelfCycleSource);
  ZC_REQUIRE(selfFailures.size() == 1);
  ZC_EXPECT(selfFailures[0].diagnostic == SignatureSourceDiagnostic::HeritageCycle);
  ZC_EXPECT(!markerShapeInventoryPublishes(kBehaviorCycleSource));
  ZC_EXPECT(!markerShapeInventoryPublishes(kSelfCycleSource));
}

#define ZOM_EXPECT_HERITAGE_FAILURE(SOURCE, DIAGNOSTIC)                         \
  do {                                                                          \
    const auto failures = validateHeritage(SOURCE);                             \
    ZC_REQUIRE(failures.size() == 1);                                           \
    ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::DIAGNOSTIC); \
  } while (false)

ZC_TEST("InterfaceHeritageValidator rejects an unresolved super-interface") {
  ZOM_EXPECT_HERITAGE_FAILURE(kHeritageUndefinedSource, HeritageParentNotFound);
}

ZC_TEST("InterfaceHeritageValidator rejects a non-interface super-interface") {
  ZOM_EXPECT_HERITAGE_FAILURE(kHeritageNonInterfaceSource, HeritageParentNotInterface);
}

ZC_TEST("InterfaceHeritageValidator rejects a duplicated super-interface") {
  ZOM_EXPECT_HERITAGE_FAILURE(kHeritageDuplicateSource, HeritageDuplicateParent);
}

ZC_TEST("InterfaceHeritageValidator rejects a generic parameter super-interface") {
  ZOM_EXPECT_HERITAGE_FAILURE(kHeritageTypeParameterSource, HeritageParentIsTypeParameter);
}

// An acyclic chain, including a transitive three-level chain, publishes no
// heritage failures.
ZC_TEST("InterfaceHeritageValidator publishes a valid inheritance chain") {
  ZC_EXPECT(validateHeritage(kSafeInheritanceSource).size() == 0);
  ZC_EXPECT(validateHeritage(kHeritageValidChainSource).size() == 0);
}

ZC_TEST("InterfaceHeritageValidator diagnoses normalized alias and qualified parents") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Generic<T> { fn apply(this); }
alias Alias<T> = Generic<T>;
interface Marker {}
alias Mark = Marker;
alias Number = i32;
alias Loop = Loop;
alias Cycle = ThroughAlias;
interface MissingDirectArguments : Generic {}
interface MissingAliasArguments : Alias {}
interface NonInterface : Number {}
interface Duplicate : app::Marker + Mark {}
interface ThroughAlias : Cycle {}
interface ThroughLoop : Loop {}
)zom"_zc;
  const auto failures = validateHeritage(source);
  size_t arity = 0;
  size_t nonInterface = 0;
  size_t duplicate = 0;
  size_t cycle = 0;
  size_t aliasCycle = 0;
  for (const auto& failure : failures) {
    arity += failure.diagnostic == SignatureSourceDiagnostic::ExplicitTypeArgumentCountMismatch;
    nonInterface += failure.diagnostic == SignatureSourceDiagnostic::HeritageParentNotInterface;
    duplicate += failure.diagnostic == SignatureSourceDiagnostic::HeritageDuplicateParent;
    cycle += failure.diagnostic == SignatureSourceDiagnostic::HeritageCycle;
    aliasCycle += failure.diagnostic == SignatureSourceDiagnostic::RecursiveTypeAliasCycle;
  }
  ZC_EXPECT(failures.size() == 6);
  ZC_EXPECT(arity == 2);
  ZC_EXPECT(nonInterface == 1);
  ZC_EXPECT(duplicate == 1);
  ZC_EXPECT(cycle == 1);
  ZC_EXPECT(aliasCycle == 1);
}

#undef ZOM_EXPECT_HERITAGE_FAILURE
}  // namespace

// An unknown binding name in a dyn head is a source malformation, not a
// compiler invariant: the signature stage source-rejects with ZOM4108 at the
// binding site and carries the written name plus the principal interface as
// typed arguments.
ZC_TEST("SignatureFactsBuilder source-rejects an unknown dyn associated type binding") {
  auto result = buildSignatures(kUnknownAssociatedBindingSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  const auto& failure = failures[0];
  ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::DynUnknownAssociatedTypeBinding);
  ZC_REQUIRE(failure.arguments.size() == 2);
  ZC_REQUIRE(failure.arguments[0].variant().is<SignatureIdentifierDisplayArg>());
  ZC_EXPECT(failure.arguments[0].variant().get<SignatureIdentifierDisplayArg>().identifier.text() ==
            "Bogus"_zc);
  ZC_REQUIRE(failure.arguments[1].variant().is<SignatureDefinitionDisplayArg>());
}

// An inherited associated-type name is reported with the dedicated 4109
// unsupported diagnostic rather than mislabeled unknown (4108) and never as an
// invariant; the parameter position drains through the same sink.
ZC_TEST("SignatureFactsBuilder source-rejects an inherited dyn associated type binding") {
  auto result = buildSignatures(kInheritedAssociatedBindingSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::DynInheritedAssociatedTypeBindingUnsupported);
  ZC_REQUIRE(failures[0].arguments[0].variant().is<SignatureIdentifierDisplayArg>());
  ZC_EXPECT(
      failures[0].arguments[0].variant().get<SignatureIdentifierDisplayArg>().identifier.text() ==
      "Item"_zc);
}

ZC_TEST("SignatureFactsBuilder source-rejects an unknown dyn binding in a parameter type") {
  auto result = buildSignatures(kUnknownBindingParameterSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::DynUnknownAssociatedTypeBinding);
}

ZC_TEST("SignatureFactsBuilder rejects extern declarations in the runtime symbol domain") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
extern "C" {
  fn __zom_heap_alloc(size: i64, alignment: i64) -> i64;
}
)zom"_zc);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  bool sawRuntimeRejection = false;
  for (const auto& failure : failures) {
    if (failure.diagnostic == SignatureSourceDiagnostic::ExternDeclarationSemanticsUnavailable) {
      sawRuntimeRejection = true;
    }
  }
  ZC_EXPECT(sawRuntimeRejection);
}

// RFC 0066 D281 fail-closed component gate: the buildSignatures fixture is a
// user (non-core) package, so an intrinsic declaration there must be rejected
// with IntrinsicDeclarationOutsideCore rather than silently admitted. There is
// no default-allow path that a later change could loosen.
ZC_TEST("SignatureFactsBuilder rejects an intrinsic declaration outside the core component") {
  const zc::StringPtr kUserIntrinsicSource = R"zom(
class RecoveryOwner {}
#[zom::intrinsic(role = task_spawn)]
fn __zom_task_spawn(handle: i64) -> i64;
)zom";
  auto result = buildSignatures(kUserIntrinsicSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  bool sawGate = false;
  for (const auto& failure : failures) {
    if (failure.diagnostic == SignatureSourceDiagnostic::IntrinsicDeclarationOutsideCore) {
      sawGate = true;
    }
  }
  ZC_EXPECT(sawGate);
}

// RFC 0066 D281 conflict gate code path: in a user (non-core) package every
// intrinsic declaration fails the component gate before role occupancy is
// recorded, so two same-role declarations must each be fail-closed rejected.
// The session-scoped occupancy branch that rejects two admitted core
// declarations (including across modules) is covered by the
// CompilerSession cross-module role conflict integration test.
ZC_TEST("SignatureFactsBuilder rejects every non-core intrinsic declaration") {
  const zc::StringPtr kDuplicateRoleSource = R"zom(
class RecoveryOwner {}
#[zom::intrinsic(role = task_join)]
fn first_intrinsic(handle: i64) -> i64;
#[zom::intrinsic(role = task_join)]
fn second_intrinsic(handle: i64) -> i64;
)zom";
  auto result = buildSignatures(kDuplicateRoleSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  size_t gateCount = 0;
  for (const auto& failure : failures) {
    if (failure.diagnostic == SignatureSourceDiagnostic::IntrinsicDeclarationOutsideCore) {
      ++gateCount;
    }
  }
  ZC_EXPECT(gateCount == 2);
}

// A dyn principal that resolves to a non-interface definition is source
// rejected at the principal node rather than surfacing as an invariant.
ZC_TEST("SignatureFactsBuilder source-rejects a non-interface dyn principal") {
  auto result = buildSignatures(kNonInterfacePrincipalSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  const auto& failure = failures[0];
  ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::DynPrincipalNotInterface);
  ZC_REQUIRE(failure.arguments.size() == 1);
  ZC_REQUIRE(failure.arguments[0].variant().is<SignatureDefinitionDisplayArg>());
}

constexpr zc::StringPtr kMemberConstantSource = R"zom(class RecoveryOwner {}
class Holder {
    const y: i32 = 1;
}
)zom"_zc;

constexpr zc::StringPtr kModuleDestructuringSource = R"zom(class RecoveryOwner {}
let [a, b] = [1, 2];
)zom"_zc;

// A class-body `const` member is grammar the parser and binder accept, but the
// signature stage has no producer for a member-scoped compile-time constant.
// It must drain as ZOM4134 on the source rail, not surface as an invariant.
ZC_TEST("SignatureFactsBuilder source-rejects a member-scoped const") {
  auto result = buildSignatures(kMemberConstantSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::MemberConstantSemanticsUnavailable);
}

// A module-scope destructuring binding carries a non-empty pattern path and a
// non-identifier leaf. One declarator introduces both leaves, so the
// declaration drains once as ZOM4135 rather than once per leaf.
ZC_TEST("SignatureFactsBuilder source-rejects a module-scope destructuring binding") {
  auto result = buildSignatures(kModuleDestructuringSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::DestructuringBindingSemanticsUnavailable);
}

constexpr zc::StringPtr kTypeExpressionUnsupportedSource = R"zom(class RecoveryOwner {}
let x: i32 = 10;
let y: typeof x = 20;
)zom"_zc;

constexpr zc::StringPtr kFunctionTypeBoundSource = R"zom(class RecoveryOwner {}
fn constrained<T: fn(i32, i32) -> i32>(value: T) -> T {
    return value;
}
)zom"_zc;

// A `typeof` type annotation has no producer at the signature stage. It must
// drain as ZOM4136 rather than reaching a MissingRequiredFact invariant.
ZC_TEST("SignatureFactsBuilder source-rejects an unsupported type expression") {
  auto result = buildSignatures(kTypeExpressionUnsupportedSource, true);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable);
}

// A function-type generic bound has no interface meaning. buildGenericBound
// promises every rejected bound is a registered source failure, so this must
// drain as ZOM4136 instead of returning zc::none silently.
ZC_TEST("SignatureFactsBuilder source-rejects a function-type generic bound") {
  auto result = buildSignatures(kFunctionTypeBoundSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::TypeExpressionSemanticsUnavailable);
}

constexpr zc::StringPtr kImplAssociatedAssignmentSource = R"zom(class RecoveryOwner {}
interface Iterator {
    type Item;
}
struct Bytes {
    value: u8,
}
impl Iterator for Bytes {
    type Item = u8;
}
)zom"_zc;

constexpr zc::StringPtr kImplAssociatedNotMemberSource = R"zom(class RecoveryOwner {}
interface Iterator {
    type Item;
}
struct Bytes {
    value: u8,
}
impl Iterator for Bytes {
    type Item = u8;
    type Bogus = u8;
}
)zom"_zc;

constexpr zc::StringPtr kImplAssociatedMissingSource = R"zom(class RecoveryOwner {}
interface Iterator {
    type Item;
}
struct Bytes {
    value: u8,
}
impl Iterator for Bytes {}
)zom"_zc;

constexpr zc::StringPtr kAssociatedBoundUndefinedSource = R"zom(class RecoveryOwner {}
interface Collection {
    type Error : Missing;
}
)zom"_zc;

constexpr zc::StringPtr kAssociatedBoundNonInterfaceSource = R"zom(class RecoveryOwner {}
struct Bound {
    value: u8,
}
interface Collection {
    type Item : Bound;
}
)zom"_zc;

constexpr zc::StringPtr kTypeNameUnresolvedSource = R"zom(class RecoveryOwner {}
fn f(x: Missing) -> u8 {
    return 0;
}
)zom"_zc;

constexpr zc::StringPtr kDynTypeAsBoundSource = R"zom(class RecoveryOwner {}
interface I {}
fn g<T: dyn I>() -> u8 {
    return 0;
}
)zom"_zc;

constexpr zc::StringPtr kAssociatedMultiBoundSource = R"zom(class RecoveryOwner {}
interface Show {}
interface Hash {}
interface FullAssoc {
    type Element<T, U> : Show + Hash;
}
)zom"_zc;

constexpr zc::StringPtr kGenericParameterMultiBoundSource = R"zom(class RecoveryOwner {}
interface Show {}
interface Hash {}
fn g<T: Show + Hash>(x: T) -> u8 {
    return 0;
}
)zom"_zc;

constexpr zc::StringPtr kDuplicateInterfaceBoundSource = R"zom(class RecoveryOwner {}
interface Show {}
interface FullAssoc {
    type Element : Show + Show;
}
)zom"_zc;

constexpr zc::StringPtr kPrimitiveGenericBoundSource = R"zom(class RecoveryOwner {}
struct Holder<T: i32> {
    value: T,
}
)zom"_zc;

constexpr zc::StringPtr kNonInterfaceGenericBoundSource = R"zom(class RecoveryOwner {}
struct Plain {
    value: i32,
}
struct Holder<T: Plain> {
    value: T,
}
)zom"_zc;

constexpr zc::StringPtr kImplGenericAssociatedAssignmentSource = R"zom(class RecoveryOwner {}
interface Iterator {
    type Iter<T>;
}
struct Bytes {
    value: u8,
}
impl Iterator for Bytes {
    type Iter<T> = u8;
}
)zom"_zc;

// A well-formed impl assignment to an interface-declared associated type
// publishes through the impl head rather than crashing the signature or module
// interface stages.
ZC_TEST("SignatureFactsBuilder publishes an impl associated type assignment") {
  auto result = buildSignatures(kImplAssociatedAssignmentSource);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

ZC_TEST("SignatureFactsBuilder source-rejects an impl assignment to a non-member") {
  auto result = buildSignatures(kImplAssociatedNotMemberSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::ImplAssociatedTypeNotMember);
  ZC_REQUIRE(failures[0].arguments.size() == 2);
  ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureIdentifierDisplayArg>());
  ZC_EXPECT(
      failures[0].arguments[0].variant().get<SignatureIdentifierDisplayArg>().identifier.text() ==
      "Bogus"_zc);
  ZC_EXPECT(failures[0].arguments[1].variant().is<SignatureDefinitionDisplayArg>());
}

ZC_TEST("SignatureFactsBuilder source-rejects an impl missing a required associated type") {
  auto result = buildSignatures(kImplAssociatedMissingSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::ImplMissingAssociatedType);
  ZC_REQUIRE(failures[0].arguments.size() == 2);
  ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureDefinitionDisplayArg>());
  ZC_EXPECT(failures[0].arguments[1].variant().is<SignatureDefinitionDisplayArg>());
}

ZC_TEST("SignatureFactsBuilder source-rejects an unresolved associated type bound") {
  auto result = buildSignatures(kAssociatedBoundUndefinedSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::AssociatedTypeBoundNotFound);
}

ZC_TEST("SignatureFactsBuilder source-rejects a non-interface associated type bound") {
  auto result = buildSignatures(kAssociatedBoundNonInterfaceSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::AssociatedTypeBoundNotInterface);
  ZC_REQUIRE(failures[0].arguments.size() == 1);
  ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureDefinitionDisplayArg>());
}

// An unresolvable named type in a parameter signature is closed on the source
// rail at the shared type builder instead of a MissingRequiredFact invariant.
ZC_TEST("SignatureFactsBuilder source-rejects an unresolved named type") {
  auto result = buildSignatures(kTypeNameUnresolvedSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::TypeNameUnresolved);
  ZC_REQUIRE(failures[0].arguments.size() == 1);
  ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureIdentifierDisplayArg>());
  ZC_EXPECT(
      failures[0].arguments[0].variant().get<SignatureIdentifierDisplayArg>().identifier.text() ==
      "Missing"_zc);
}

// A dyn existential used as a generic parameter bound is rejected at the bound
// site rather than falling through to an invariant.
ZC_TEST("SignatureFactsBuilder source-rejects a dyn type used as a bound") {
  auto result = buildSignatures(kDynTypeAsBoundSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::DynTypeNotAllowedAsBound);
}

// Multiple associated type bounds are canonicalized in ascending order, so a
// well-formed two-bound declaration publishes instead of failing canonical
// encoding.
ZC_TEST("SignatureFactsBuilder publishes an associated type with multiple bounds") {
  auto result = buildSignatures(kAssociatedMultiBoundSource);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

// Generic parameter behavior bounds are likewise canonicalized in ascending
// order; `T: Show + Hash` must publish rather than fail canonical encoding.
ZC_TEST("SignatureFactsBuilder publishes a generic parameter with multiple bounds") {
  auto result = buildSignatures(kGenericParameterMultiBoundSource);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

// Listing the same interface bound twice is a source malformation, not a
// canonical-encoding invariant.
ZC_TEST("SignatureFactsBuilder source-rejects a duplicated interface bound") {
  auto result = buildSignatures(kDuplicateInterfaceBoundSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::DuplicateInterfaceBound);
  ZC_REQUIRE(failures[0].arguments.size() == 1);
  ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureDefinitionDisplayArg>());
}

// A primitive type is not an interface trait; naming one in a generic
// parameter bound drains at the bound site with ZOM4130 instead of an
// invariant. The nominal build and each member's owner-generic rebuild share
// the same bound site, so the raw builder may list identical facts more than
// once; the publication pipeline deduplicates them.
ZC_TEST("SignatureFactsBuilder source-rejects a primitive type used as a generic bound") {
  auto result = buildSignatures(kPrimitiveGenericBoundSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() >= 1);
  for (const auto& failure : failures) {
    ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::PrimitiveTypeBoundUnsupported);
    ZC_REQUIRE(failure.arguments.size() == 1);
    ZC_EXPECT(failure.arguments[0].variant().is<SignaturePrimitiveTypeDisplayArg>());
    ZC_EXPECT(failure.arguments[0].variant().get<SignaturePrimitiveTypeDisplayArg>().kind ==
              type::semantic::PrimitiveKind::I32);
  }
}

// A bound name that resolves to a struct (a nominal that is not an interface)
// is rejected on the bound site with ZOM4129 and the offending definition.
ZC_TEST("SignatureFactsBuilder source-rejects a non-interface generic bound") {
  auto result = buildSignatures(kNonInterfaceGenericBoundSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() >= 1);
  for (const auto& failure : failures) {
    ZC_EXPECT(failure.diagnostic == SignatureSourceDiagnostic::GenericBoundNotInterface);
    ZC_REQUIRE(failure.arguments.size() == 1);
    ZC_EXPECT(failure.arguments[0].variant().is<SignatureDefinitionDisplayArg>());
  }
}

// A GAT assignment in an impl block is grammatically admitted but its semantics
// are a later contract; it is refused on the source rail rather than ICEing.
ZC_TEST("SignatureFactsBuilder source-rejects an impl generic associated type assignment") {
  auto result = buildSignatures(kImplGenericAssociatedAssignmentSource);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::ImplGenericAssociatedTypeUnsupported);
}

// RFC 0057 slice 1b: a non-capturing closure with ordinary scalar value
// parameters publishes a parameterized callable signature on the closure
// definition rail. The parameter keys are synthesized content-addressed from
// the closure DefinitionKey at each ordinary position, so the canonical codec
// must accept the signature without a skeleton callable-parameter inventory
// record. VerifiedSignatureFacts means both publication and canonical
// verification passed.
ZC_TEST("SignatureFactsBuilder publishes a parameterized non-capturing closure signature") {
  constexpr zc::StringPtr source = R"zom(class RecoveryOwner {}
fn entry() -> i32 {
  let f = fn(n: i32) -> i32 { return n; };
  return f(42);
}
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<VerifiedSignatureFacts>());
  const auto& facts = result.get<VerifiedSignatureFacts>();
  size_t closureSignatures = 0;
  for (const auto& signature : facts.signatures()) {
    if (signature.definitionKind != identity::DefinitionKind::Closure) { continue; }
    ++closureSignatures;
    ZC_REQUIRE(signature.payload.variant().is<CallableSignature>());
    const auto& callable = signature.payload.variant().get<CallableSignature>();
    ZC_EXPECT(callable.genericParameters.size() == 0);
    ZC_EXPECT(callable.receiver == zc::none);
    ZC_EXPECT(callable.raises == zc::none);
    ZC_REQUIRE(callable.parameters.size() == 1);
    ZC_EXPECT(callable.parameters[0].mode == ParameterMode::Value);
    ZC_EXPECT(!callable.parameters[0].hasDefault);
  }
  ZC_EXPECT(closureSignatures == 1);
}

ZC_TEST("SignatureFactsBuilder reports an invalid closure result through source diagnostics") {
  constexpr zc::StringPtr source = R"zom(class RecoveryOwner {}
interface Result {
  fn read(this);
}
fn entry() {
  let callback = fn() -> dyn Result<Missing = i32> {};
}
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::DynUnknownAssociatedTypeBinding);
}

// A two-parameter closure publishes two synthesized keys at ordinary positions
// zero and one.
ZC_TEST("SignatureFactsBuilder publishes a two-parameter non-capturing closure signature") {
  constexpr zc::StringPtr source = R"zom(class RecoveryOwner {}
fn entry() -> i32 {
  let f = fn(a: i32, b: i32) -> i32 { return a; };
  return f(40, 2);
}
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<VerifiedSignatureFacts>());
  const auto& facts = result.get<VerifiedSignatureFacts>();
  size_t closureSignatures = 0;
  for (const auto& signature : facts.signatures()) {
    if (signature.definitionKind != identity::DefinitionKind::Closure) { continue; }
    ++closureSignatures;
    const auto& callable = signature.payload.variant().get<CallableSignature>();
    ZC_EXPECT(callable.parameters.size() == 2);
    for (const auto& parameter : callable.parameters) {
      ZC_EXPECT(parameter.mode == ParameterMode::Value);
      ZC_EXPECT(!parameter.hasDefault);
    }
  }
  ZC_EXPECT(closureSignatures == 1);
}

// Builds verified signature facts while keeping the authority session alive so
// the test can resolve the published semantic types and read canonical generic
// parameter keys through the same stores.
VerifiedSignatureFacts buildVerifiedFactsForSession(
    const tests::checker_fixture::CheckerAuthoritySession& session) {
  const auto& identities = session.identityAuthority();
  zc::Vector<ownership::AdmittedBoundModule> admitted(identities.modules().size());
  zc::Vector<MarkerShapeModuleInput> shapeInputs(identities.modules().size());
  zc::Maybe<size_t> userIndex;
  for (size_t index = 0; index < identities.modules().size(); ++index) {
    auto admission =
        ownership::SurfaceAdmissionBuilder::admit(identities.modules()[index].retain());
    ZC_REQUIRE(admission.is<ownership::AdmittedBoundModule>());
    admitted.add(zc::mv(admission).get<ownership::AdmittedBoundModule>());
    shapeInputs.add(MarkerShapeModuleInput{admitted.back()});
    if (identities.modules()[index].module() == session.module()) { userIndex = index; }
  }
  ZC_REQUIRE(userIndex != zc::none);
  auto shapeResult =
      MarkerShapeInventoryBuilder::build(session.semanticContext(), identities.fingerprint(),
                                         session.module(), shapeInputs.asPtr(), identities);
  ZC_REQUIRE(shapeResult.is<VerifiedMarkerShapeInventory>());
  auto shapes = zc::mv(shapeResult).get<VerifiedMarkerShapeInventory>();
  auto standardMarkers = driver::core_library_test::standardMarkerAuthority(
      identities, session.semanticContext(), identities.fingerprint().clone());
  ZC_REQUIRE(standardMarkers != zc::none);
  const auto copyMarker =
      ZC_ASSERT_NONNULL(standardMarkers).definition(source::core::CoreSemanticRole::Copy);
  const auto linearMarker =
      ZC_ASSERT_NONNULL(standardMarkers).definition(source::core::CoreSemanticRole::Linear);
  auto copy = identities.definition(copyMarker);
  ZC_REQUIRE(copy != zc::none);
  auto owner = identities.module(ZC_ASSERT_NONNULL(copy).record().module());
  ZC_REQUIRE(owner != zc::none);
  zc::Vector<identity::ModuleId> authorizedPreludeModules;
  authorizedPreludeModules.add(ZC_ASSERT_NONNULL(owner).handle());
  auto configuration = core::buildMarkerPolicyConfiguration(
      ZC_REQUIRE_NONNULL(source::core::initialCoreMarkerPolicyTemplate()),
      ZC_REQUIRE_NONNULL(standardMarkers));
  ZC_REQUIRE(configuration != zc::none);
  auto policyResult =
      MarkerPolicyRegistryBuilder::build(session.module(), ZC_ASSERT_NONNULL(configuration), shapes,
                                         authorizedPreludeModules.asPtr(), identities);
  ZC_REQUIRE(policyResult.is<VerifiedMarkerPolicyRegistry>());
  auto policies = zc::mv(policyResult).get<VerifiedMarkerPolicyRegistry>();
  auto result = SignatureFactsBuilder::build(SignatureFactsBuildInput{
      admitted[ZC_ASSERT_NONNULL(userIndex)], session.semanticTypes(), zc::mv(shapes),
      zc::mv(policies), identities, nullptr, nullptr, copyMarker, linearMarker});
  ZC_REQUIRE(result.is<VerifiedSignatureFacts>());
  return zc::mv(result).get<VerifiedSignatureFacts>();
}

identity::GenericParameterKey findOwnerGenericParameter(
    const binder::ImmutableDefinitionInventory& inventory, identity::DefId owner) {
  auto ownerEntry = inventory.definition(owner);
  ZC_REQUIRE(ownerEntry != zc::none);
  ZC_IF_SOME(definition, ownerEntry) {
    for (const auto& parameter : inventory.genericParameters()) {
      auto parameterOwner = parameter.record.owner().definitionKey();
      ZC_IF_SOME(expected, parameterOwner) {
        if (expected == definition.key()) { return parameter.key.clone(); }
      }
    }
  }
  ZC_FAIL_REQUIRE("missing G1 owner generic parameter");
}

// RFC 0066 G1: a method on a generic nominal sees the owner's type parameter in
// its signature types. `Task<T>::join` publishes a Move receiver and a
// parametric success type, while the method's own generic-parameter list stays
// empty because the owner parameter is visibility-only, not a method generic.
ZC_TEST("SignatureFactsBuilder publishes a Move-receiver parametric generic owner method") {
  const zc::StringPtr source = R"zom(class RecoveryOwner {}
struct Task<T> {
    public fn join(#[zom::param::move] this) -> T;
}
)zom";
  tests::checker_fixture::CheckerAuthoritySession session(source);
  const auto& inventory = session.boundModule().definitions();
  const auto taskDefinition =
      findInventoryDefinition(inventory, identity::DefinitionKind::Struct, "Task"_zc);
  const auto joinDefinition =
      findInventoryDefinition(inventory, identity::DefinitionKind::Method, "join"_zc);
  const auto ownerKey = findOwnerGenericParameter(inventory, taskDefinition);

  auto facts = buildVerifiedFactsForSession(session);
  const CallableSignature* join = nullptr;
  for (const auto& signature : facts.signatures()) {
    if (signature.definition != joinDefinition) { continue; }
    ZC_REQUIRE(signature.definitionKind == identity::DefinitionKind::Method);
    ZC_REQUIRE(signature.payload.variant().is<CallableSignature>());
    join = &signature.payload.variant().get<CallableSignature>();
  }
  ZC_REQUIRE(join != nullptr);

  // The method declares no method-level type parameters; the owner's T is
  // threaded only into the type-builder visibility set.
  ZC_EXPECT(join->genericParameters.size() == 0);
  ZC_REQUIRE(join->receiver != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(join->receiver).mode == ReceiverMode::Move);

  auto lookup = session.semanticTypes().get(join->success);
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& successData = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(successData.is<type::semantic::TypeParameterTypeData>());
  ZC_EXPECT(successData.get<type::semantic::TypeParameterTypeData>().parameter == ownerKey);
}

// RFC 0066 G1: the negative-Copy coherence fact uses a concrete instantiation
// of a generic nominal as its subject. The existing negative-impl fixtures use
// non-generic subjects; this pins that `impl !Copy for Task<i64>` parses,
// binds, and passes signature verification as one negative marker fact whose
// subject is the single-argument Task instantiation, while generic marker
// impls stay outside this slice.
ZC_TEST("SignatureFactsBuilder admits a negative Copy impl over an instantiated generic subject") {
  const zc::StringPtr source = R"zom(class RecoveryOwner {}
import core::marker::{Copy};
struct Task<T> { handle: i64, }
impl !Copy for Task<i64>;
)zom";
  tests::checker_fixture::CheckerAuthoritySession session(source);
  const auto taskDefinition = findInventoryDefinition(session.boundModule().definitions(),
                                                      identity::DefinitionKind::Struct, "Task"_zc);
  auto facts = buildVerifiedFactsForSession(session);

  size_t negativeTaskFacts = 0;
  for (const auto& fact : facts.markerFacts()) {
    if (fact.polarity != Polarity::Negative) { continue; }
    auto lookup = session.semanticTypes().get(fact.key.subject);
    ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
    const auto& subjectData = lookup.get<type::SemanticTypeLookup>().data();
    ZC_REQUIRE(subjectData.is<type::semantic::NominalTypeData>());
    const auto& nominal = subjectData.get<type::semantic::NominalTypeData>();
    if (nominal.definition != taskDefinition) { continue; }
    ++negativeTaskFacts;
    ZC_EXPECT(nominal.arguments.size() == 1);
  }
  ZC_EXPECT(negativeTaskFacts == 1);
}

ZC_TEST("SignatureFactsBuilder classifies unsupported and ill-typed module initializers") {
  constexpr auto source = R"zom(class RecoveryOwner {}
let comparison = false < true;
let arithmetic = false + true;
let logical = true && false;
let wellTyped = 1 + 2;
let mixed = [true, false, 1];
let noInit: i32;
let outOfRange: u8 = 256;
)zom"_zc;
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::InvalidComparisonOperands,
      SignatureSourceDiagnostic::InvalidBinaryOperands,
      SignatureSourceDiagnostic::ArrayElementTypeMismatch,
      SignatureSourceDiagnostic::ModuleBindingInitializerRequired,
      SignatureSourceDiagnostic::BodyLiteralOutOfRange,
  };
  expectSignatureDiagnostics(source, zc::arrayPtr(expected), true);
}

ZC_TEST("SignatureFactsBuilder compares array element types rather than syntax kinds") {
  const zc::StringPtr mismatches[] = {
      "class RecoveryOwner {}\nlet values = [1, 4294967296];\n"_zc,
      "class RecoveryOwner {}\nlet values: [i32; 2] = [1, true];\n"_zc,
  };
  constexpr SignatureSourceDiagnostic mismatchExpected[] = {
      SignatureSourceDiagnostic::ArrayElementTypeMismatch};
  for (const auto source : mismatches) {
    expectSignatureDiagnostics(source, zc::arrayPtr(mismatchExpected));
  }

  const zc::StringPtr unsupported[] = {
      "class RecoveryOwner {}\nlet values = [];\n"_zc,
      "class RecoveryOwner {}\nlet values = [(1, 2), (3, 4)];\n"_zc,
      "class RecoveryOwner {}\nlet values = [null];\n"_zc,
      "class RecoveryOwner {}\nlet values: [i32] = [1, 2];\n"_zc,
  };
  constexpr SignatureSourceDiagnostic unsupportedExpected[] = {
      SignatureSourceDiagnostic::ModuleInitializerSemanticsUnavailable};
  for (const auto source : unsupported) {
    expectSignatureDiagnostics(source, zc::arrayPtr(unsupportedExpected));
  }
}

ZC_TEST("SignatureFactsBuilder propagates array element literal range errors") {
  const zc::StringPtr sources[] = {
      "class RecoveryOwner {}\nlet values: [u8; 2] = [1, 256];\n"_zc,
      "class RecoveryOwner {}\nlet values = [1, 18446744073709551616];\n"_zc,
  };
  const zc::StringPtr anchors[] = {"256"_zc, "18446744073709551616"_zc};
  for (size_t index = 0; index < 2; ++index) {
    auto result = buildSignatures(sources[index]);
    ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
    const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
    ZC_REQUIRE(failures.size() == 1);
    ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::BodyLiteralOutOfRange);
    ZC_EXPECT(sources[index].slice(failures[0].primarySpan.byteStart(),
                                   failures[0].primarySpan.byteEnd()) == anchors[index]);
    ZC_REQUIRE(failures[0].arguments.size() == 2);
    ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureLiteralDisplayArg>());
    ZC_EXPECT(failures[0].arguments[1].variant().is<SignaturePrimitiveTypeDisplayArg>());
  }
}

ZC_TEST("SignatureFactsBuilder source-rejects normalized floating literal overflow") {
  const zc::StringPtr sources[] = {
      "class RecoveryOwner {}\nlet overflow = 1.0e999;\n"_zc,
      "class RecoveryOwner {}\nlet overflow: f32 = 1.0e999;\n"_zc,
  };
  constexpr SignatureSourceDiagnostic expected[] = {
      SignatureSourceDiagnostic::BodyLiteralOutOfRange};
  for (const auto source : sources) { expectSignatureDiagnostics(source, zc::arrayPtr(expected)); }
}

// Exact duplicate ordinary impl heads share one canonical ImplId. The later
// source occurrence is a ZOM4017 source rejection with the earlier declaration
// attached as PreviousImplHere.
ZC_TEST("SignatureFactsBuilder rejects duplicate ordinary impl heads with a prior-impl note") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface Tag { fn id(this) -> i32; }
impl Tag for i32 {}
impl Tag for i32 {}
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::ConflictingImpl);
  ZC_REQUIRE(failures[0].previousImplSpan != zc::none);
  ZC_EXPECT(ZC_ASSERT_NONNULL(failures[0].previousImplSpan).byteStart() <
            failures[0].primarySpan.byteStart());
  ZC_REQUIRE(failures[0].arguments.size() == 2);
  ZC_EXPECT(failures[0].arguments[0].variant().is<SignatureDefinitionDisplayArg>());
  ZC_EXPECT(failures[0].arguments[1].variant().is<SignatureTypeDisplayArg>());
}

// Positive/negative, repeated-positive, and repeated-negative marker heads all
// conflict on (marker, subject); the later source declaration is primary.
ZC_TEST("SignatureFactsBuilder rejects every conflicting marker polarity order") {
  constexpr auto positiveNegative = R"zom(class RecoveryOwner {}
interface Flag {}
unsafe impl Flag for i32;
impl !Flag for i32;
)zom"_zc;
  constexpr auto negativePositive = R"zom(class RecoveryOwner {}
interface Flag {}
impl !Flag for i32;
unsafe impl Flag for i32;
)zom"_zc;
  constexpr auto twicePositive = R"zom(class RecoveryOwner {}
interface Flag {}
unsafe impl Flag for i32;
unsafe impl Flag for i32;
)zom"_zc;
  constexpr auto twiceNegative = R"zom(class RecoveryOwner {}
interface Flag {}
impl !Flag for i32;
impl !Flag for i32;
)zom"_zc;
  constexpr auto nominalConflict = R"zom(class RecoveryOwner {}
interface Flag {}
class Here {}
unsafe impl Flag for Here;
impl !Flag for Here;
)zom"_zc;
  for (const auto text :
       {positiveNegative, negativePositive, twicePositive, twiceNegative, nominalConflict}) {
    auto result = buildSignatures(text);
    ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
    const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
    ZC_REQUIRE(failures.size() == 1);
    ZC_EXPECT(failures[0].diagnostic == SignatureSourceDiagnostic::ConflictingImpl);
    ZC_REQUIRE(failures[0].previousImplSpan != zc::none);
    ZC_EXPECT(ZC_ASSERT_NONNULL(failures[0].previousImplSpan).byteStart() <
              failures[0].primarySpan.byteStart());
  }
}

// A local marker makes the declaration local even when the outer subject head
// is primitive, a tuple, or transparently aliased to a primitive. This is the
// accepted side of Chapter 22.2; the imported-marker side is covered by the
// session package fixtures.
// The accepted half of the investigation matrix: disjoint markers, two
// markers on one subject, a standalone positive, a standalone negative, and a
// standalone ordinary impl all publish verified facts.
ZC_TEST("SignatureFactsBuilder accepts disjoint and standalone local impl heads") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface First {}
interface Second {}
interface Flag {}
interface Negated {}
interface Tag { fn id(this) -> i32; }
struct A {}
struct B {}
unsafe impl First for A;
unsafe impl Second for B;
unsafe impl First for i32;
unsafe impl Second for i32;
unsafe impl Flag for i32;
impl !Negated for i32;
impl Tag for i32 { fn id(this) -> i32 { return 9; } }
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_REQUIRE(result.is<VerifiedSignatureFacts>());
  ZC_EXPECT(result.get<VerifiedSignatureFacts>().implHeads().size() == 1);
  ZC_EXPECT(result.get<VerifiedSignatureFacts>().markerFacts().size() == 6);
}

ZC_TEST("SignatureFactsBuilder accepts local marker impls over every outer head") {
  constexpr auto source = R"zom(class RecoveryOwner {}
interface FlagI32 {}
interface FlagAlias {}
interface FlagTuple {}
interface FlagNeg {}
alias MyInteger = i32;
unsafe impl FlagI32 for i32;
unsafe impl FlagAlias for MyInteger;
unsafe impl FlagTuple for (i32, i32);
impl !FlagNeg for i32;
)zom"_zc;
  auto result = buildSignatures(source);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

// Mutable module bindings publish their writable static image on the value
// signature; they are never substituted as compile-time constants at use sites.
ZC_TEST("SignatureFactsBuilder admits mutable scalar module bindings with static image") {
  tests::checker_fixture::CheckerAuthoritySession session(R"zom(class RecoveryOwner {}
mut counter: i32 = 1;
mut flag = true;
mut text: str = "hi";
)zom"_zc);
  auto facts = buildVerifiedFactsForSession(session);
  const auto& inventory = session.boundModule().definitions();
  const zc::StringPtr names[] = {"counter"_zc, "flag"_zc, "text"_zc};
  size_t checked = 0;
  for (const auto name : names) {
    const auto definition =
        findInventoryDefinition(inventory, identity::DefinitionKind::Static, name);
    bool found = false;
    for (const auto& signature : facts.signatures()) {
      if (signature.definition != definition) continue;
      found = true;
      ZC_REQUIRE(signature.payload.variant().is<ValueSignature>());
      const auto& value = signature.payload.variant().get<ValueSignature>();
      ZC_EXPECT(value.mutability == Mutability::Mutable);
      ZC_EXPECT(value.hasInitializer);
      ZC_EXPECT(value.constantValue != zc::none);
    }
    ZC_EXPECT(found);
    ++checked;
  }
  ZC_EXPECT(checked == 3);
}

// An extern-block variable declaration is grammar the parser and binder accept,
// but the FFI surface cannot produce a module binding yet. It drains as ZOM4127
// instead of reaching the module-binding declarator contract invariant.
ZC_TEST("SignatureFactsBuilder source-rejects an extern variable declaration") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
extern "C" {
  variable errno: i32;
}
)zom"_zc);
  ZC_REQUIRE(result.is<SignatureFactsSourceRejected>());
  const auto& failures = result.get<SignatureFactsSourceRejected>().failures;
  ZC_REQUIRE(failures.size() == 1);
  ZC_EXPECT(failures[0].diagnostic ==
            SignatureSourceDiagnostic::ExternDeclarationSemanticsUnavailable);
}

ZC_TEST("SignatureFactsBuilder admits dynamic and aggregate mutable module initializers") {
  tests::checker_fixture::CheckerAuthoritySession session(R"zom(class RecoveryOwner {}
struct Pair { a: i32, b: i32 }
enum Choice { Small, Large }
mut seed: i32 = 1;
mut derived: i32 = seed + 2;
mut arr: [i32; 2] = [seed, 3];
mut pair: Pair = Pair { a: seed, b: 2 };
mut choice: Choice = Choice::Large;
)zom"_zc);
  auto facts = buildVerifiedFactsForSession(session);
  const auto& inventory = session.boundModule().definitions();
  struct Expectation final {
    zc::StringPtr name;
    bool hasImage;
  };
  const Expectation expectations[] = {{"seed"_zc, true},
                                      {"derived"_zc, false},
                                      {"arr"_zc, false},
                                      {"pair"_zc, false},
                                      {"choice"_zc, true}};
  for (const auto& expectation : expectations) {
    const auto definition =
        findInventoryDefinition(inventory, identity::DefinitionKind::Static, expectation.name);
    bool found = false;
    for (const auto& signature : facts.signatures()) {
      if (signature.definition != definition) continue;
      found = true;
      ZC_REQUIRE(signature.payload.variant().is<ValueSignature>());
      const auto& value = signature.payload.variant().get<ValueSignature>();
      ZC_EXPECT(value.mutability == Mutability::Mutable);
      ZC_EXPECT(value.hasInitializer);
      ZC_EXPECT((value.constantValue != zc::none) == expectation.hasImage);
    }
    ZC_EXPECT(found);
  }
}

// A proven Copy, non-Linear, deinit-free storage slice admits primitives,
// fixed arrays, and local nominal aggregates for both constant images and
// restricted runtime initializers.
ZC_TEST("SignatureFactsBuilder admits proven Copy module storage values") {
  tests::checker_fixture::CheckerAuthoritySession session(R"zom(class RecoveryOwner {}
import core::marker::{Copy};
struct Pair { a: i32, b: bool }
struct Boxed { value: i32 }
unsafe impl Copy for Boxed;
enum Choice { Small, Large }
mut scalar: i32 = 1;
mut pair_value: Pair = Pair { a: 2, b: true };
mut boxed_value: Boxed = Boxed { value: 4 };
mut choice_value: Choice = Choice::Large;
mut array_value: [Pair; 2] = [Pair { a: 1, b: false }, Pair { a: 2, b: true }];
mut dynamic_pair: Pair = Pair { a: scalar, b: true };
)zom"_zc);
  auto facts = buildVerifiedFactsForSession(session);
  const auto& inventory = session.boundModule().definitions();
  const zc::StringPtr names[] = {"scalar"_zc,       "pair_value"_zc,  "boxed_value"_zc,
                                 "choice_value"_zc, "array_value"_zc, "dynamic_pair"_zc};
  size_t checked = 0;
  for (const auto name : names) {
    const auto definition =
        findInventoryDefinition(inventory, identity::DefinitionKind::Static, name);
    bool found = false;
    for (const auto& signature : facts.signatures()) {
      if (signature.definition != definition) continue;
      found = true;
      ZC_REQUIRE(signature.payload.variant().is<ValueSignature>());
      const auto& value = signature.payload.variant().get<ValueSignature>();
      ZC_EXPECT(value.mutability == Mutability::Mutable);
      ZC_EXPECT(value.hasInitializer);
      if (name == "dynamic_pair"_zc) { ZC_EXPECT(value.constantValue == zc::none); }
    }
    ZC_EXPECT(found);
    ++checked;
  }
  ZC_EXPECT(checked == 6);
}

// The storage gate requires a positive Copy proof, a non-Linear proof, and no
// deinit/Destructor obligation across the transitive stored components.
ZC_TEST("SignatureFactsBuilder rejects non-Copy, Linear, deinit and generic module storage") {
  const auto storageExpected = SignatureSourceDiagnostic::ModuleStorageTypeUnsupported;
  expectSignatureDiagnosticsRepeated(R"zom(class RecoveryOwner {}
import core::marker::{Copy, Linear};
struct CellNegCopy { value: i32 }
impl !Copy for CellNegCopy;
struct CellLinear { value: i32 }
unsafe impl Linear for CellLinear;
struct Holder { cell: CellNegCopy }
struct Managed { value: i32, deinit() {} }
struct Box<T> { value: T }
mut seed: i32 = 3;
mut explicit_neg_copy: CellNegCopy = CellNegCopy { value: 3 };
mut explicit_linear: CellLinear = CellLinear { value: 3 };
mut dynamic_neg_copy: CellNegCopy = CellNegCopy { value: seed };
mut holder: Holder = Holder { cell: CellNegCopy { value: 3 } };
mut array_neg_copy: [CellNegCopy; 2] = [CellNegCopy { value: 1 }, CellNegCopy { value: 2 }];
mut array_linear: [CellLinear; 1] = [CellLinear { value: seed }];
mut managed_explicit: Managed = Managed { value: 3 };
mut inferred_neg_copy = CellNegCopy { value: 3 };
mut inferred_linear = CellLinear { value: 7 };
mut inferred_managed = Managed { value: 3 };
mut inferred_neg_copy_array = [CellNegCopy { value: 1 }, CellNegCopy { value: 2 }];
mut inferred_linear_array = [CellLinear { value: 1 }, CellLinear { value: 2 }];
mut boxed_annotated: Box<i32> = Box { value: 1 };
mut boxed_inferred = Box { value: 1 };
)zom"_zc,
                                     storageExpected, 14, true);
}

ZC_TEST("SignatureFactsBuilder rejects constant zero divisors and out-of-range shifts") {
  const auto arithmeticExpected = SignatureSourceDiagnostic::ConstantArithmeticFailure;
  expectSignatureDiagnosticsRepeated(R"zom(class RecoveryOwner {}
mut seed: i32 = 1;
mut zero: i32 = 0;
mut minus_one: i32 = 1 - 1;
mut count64: i32 = 64;
mut count32: i32 = 32;
mut count_negative: i32 = -1;
mut count_arithmetic: i32 = 1 - 2;
mut bad_div_zero: i32 = seed / 0;
mut bad_rem_zero: i32 = seed % 0;
mut bad_shl_wide: i32 = seed << 64;
mut bad_shr_wide: i32 = seed >> 32;
mut bad_shl_negative_literal: i32 = seed << (0 - 1);
mut bad_div_zero_storage: i32 = seed / zero;
mut bad_rem_zero_storage: i32 = seed % zero;
mut bad_div_zero_sum: i32 = seed / (zero + 0);
mut bad_div_minus_one: i32 = seed / minus_one;
mut bad_div_negated_zero: i32 = seed / (-zero);
mut bad_shl_count64: i32 = seed << count64;
mut bad_shr_count32: i32 = seed >> count32;
mut bad_shr_count_negative: i32 = seed >> count_negative;
mut bad_shl_count_arithmetic: i32 = seed << count_arithmetic;
)zom"_zc,
                                     arithmeticExpected, 14, true);
}

ZC_TEST("SignatureFactsBuilder admits dynamic symbolic arithmetic with valid mirrors") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
mut seed: i32 = 1;
mut zero: i32 = 0;
mut two: i32 = 2;
mut value_add: i32 = seed + zero;
mut value_div: i32 = seed / two;
mut count: i32 = 3;
mut value_shift: i32 = seed << count;
mut plus: i32 = +zero;
mut flipped: i32 = ~zero;
mut flag: bool = true;
mut negated: bool = !flag;
mut factor32: f32 = 1.5;
mut signed32: f32 = -factor32;
mut factor64: f64 = 2.5;
mut signed64: f64 = -factor64;
mut sum64: f64 = factor64 + 2.0;
mut product32: f32 = factor32 * 2.0;
)zom"_zc,
                                true);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

ZC_TEST("SignatureFactsBuilder keeps float runtime initializer chains symbolic") {
  tests::checker_fixture::CheckerAuthoritySession session(R"zom(class RecoveryOwner {}
mut factor: f64 = 1.5;
mut sum: f64 = factor + 2.0;
)zom"_zc);
  auto facts = buildVerifiedFactsForSession(session);
  const auto& inventory = session.boundModule().definitions();
  const auto definition =
      findInventoryDefinition(inventory, identity::DefinitionKind::Static, "sum"_zc);
  bool found = false;
  for (const auto& signature : facts.signatures()) {
    if (signature.definition != definition) continue;
    found = true;
    ZC_REQUIRE(signature.payload.variant().is<ValueSignature>());
    const auto& value = signature.payload.variant().get<ValueSignature>();
    ZC_EXPECT(value.mutability == Mutability::Mutable);
    ZC_EXPECT(value.constantValue == zc::none);
    ZC_REQUIRE(value.runtimeConstantMirror != zc::none);
    ZC_IF_SOME(mirror, value.runtimeConstantMirror) {
      auto floatValue = mirror.floatValue();
      ZC_REQUIRE(floatValue != zc::none);
      ZC_EXPECT(ZC_ASSERT_NONNULL(floatValue).width == CanonicalFloatWidth::Bits64);
    }
  }
  ZC_EXPECT(found);
}

ZC_TEST("SignatureFactsBuilder rejects arithmetic traps through runtime constant mirrors") {
  const auto arithmeticExpected = SignatureSourceDiagnostic::ConstantArithmeticFailure;
  expectSignatureDiagnosticsRepeated(R"zom(class RecoveryOwner {}
mut seed: i32 = 1;
mut z: i32 = seed - 1;
mut shifted_count: i32 = seed + 31;
mut negative_count: i32 = -seed;
mut z2: i32 = z + 0;
mut z3: i32 = ~(seed - 1) + 1;
mut minv: i32 = -2147483647 - 1;
mut one: i32 = 1;
mut neg: i32 = -one;
mut minv8: i8 = -127 - 1;
mut minv16: i16 = -32767 - 1;
mut minv64: i64 = -9223372036854775807 - 1;
mut m2: i32 = minv + 0;
mut maxv: i32 = 2147483647;
mut neg64: i64 = -1;
mut seed_u8: u8 = 1;
mut seed_f64: f64 = 1.0;
mut zero_f64: f64 = 0.0;
mut big_f64: f64 = 1e308;
mut big_f32: f32 = 3.0e38;
mut bad_div_z: i32 = seed / z;
mut bad_rem_z: i32 = seed % z;
mut bad_shl_count: i32 = seed << shifted_count;
mut bad_shr_negative: i32 = seed >> negative_count;
mut bad_div_z2: i32 = seed / z2;
mut bad_div_z3: i32 = seed / z3;
mut bad_div_minv_neg: i32 = minv / neg;
mut bad_rem_minv_neg: i32 = minv % neg;
mut bad_neg_minv8: i8 = -minv8;
mut bad_neg_minv16: i16 = -minv16;
mut bad_neg_minv32: i32 = -minv;
mut bad_neg_minv64: i64 = -minv64;
mut bad_neg_m2: i32 = -m2;
mut bad_add_max: i32 = maxv + 1;
mut bad_mul_max: i32 = maxv * 2;
mut bad_div_minv64: i64 = minv64 / neg64;
mut bad_rem_minv64: i64 = minv64 % neg64;
mut bad_shl_negative_literal: i32 = seed << -1;
mut bad_shl_u8: u8 = seed_u8 << 8;
mut bad_div_f64: f64 = seed_f64 / zero_f64;
mut bad_rem_f64: f64 = seed_f64 % zero_f64;
mut bad_mul_big_f64: f64 = big_f64 * 10.0;
mut bad_mul_big_f32: f32 = big_f32 * 2.0;
)zom"_zc,
                                     arithmeticExpected, 23, true);
}

ZC_TEST("SignatureFactsBuilder keeps runtime constant mirrors separate from constant images") {
  tests::checker_fixture::CheckerAuthoritySession session(R"zom(class RecoveryOwner {}
mut seed: i32 = 5;
mut rem: i32 = seed % 3;
mut quotient: i32 = seed / (seed + 1);
mut shift_seed: i32 = 1;
mut count: i32 = 5;
mut shifted: i32 = shift_seed << count;
mut wide_seed: u32 = 1;
mut wide_shifted: u32 = wide_seed << 31;
enum Choice { Small, Large(i32) }
mut choice_seed: i32 = 4;
mut dynamic_choice: Choice = Choice::Large(choice_seed);
)zom"_zc);
  auto facts = buildVerifiedFactsForSession(session);
  const auto& inventory = session.boundModule().definitions();
  struct Expectation final {
    zc::StringPtr name;
    uint64_t magnitude;
  };
  const Expectation expectations[] = {
      {"rem"_zc, 2}, {"quotient"_zc, 0}, {"shifted"_zc, 32}, {"wide_shifted"_zc, 2147483648ULL}};
  for (const auto& expectation : expectations) {
    const auto definition =
        findInventoryDefinition(inventory, identity::DefinitionKind::Static, expectation.name);
    bool found = false;
    for (const auto& signature : facts.signatures()) {
      if (signature.definition != definition) continue;
      found = true;
      ZC_REQUIRE(signature.payload.variant().is<ValueSignature>());
      const auto& value = signature.payload.variant().get<ValueSignature>();
      ZC_EXPECT(value.mutability == Mutability::Mutable);
      ZC_EXPECT(value.constantValue == zc::none);
      ZC_REQUIRE(value.runtimeConstantMirror != zc::none);
      ZC_IF_SOME(mirror, value.runtimeConstantMirror) {
        auto integer = mirror.integerValue();
        ZC_REQUIRE(integer != zc::none);
        uint64_t magnitude = 0;
        for (const uint8_t byte : ZC_ASSERT_NONNULL(integer).magnitude) {
          magnitude = (magnitude << 8) | byte;
        }
        ZC_EXPECT(magnitude == expectation.magnitude);
      }
    }
    ZC_EXPECT(found);
  }
}

ZC_TEST("SignatureFactsBuilder admits inferred and annotated Copy module storage") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
struct Pair { value: i32 }
mut seed = 1;
mut pair = Pair { value: 1 };
mut annotated_pair: Pair = Pair { value: 1 };
)zom"_zc,
                                true);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

ZC_TEST("SignatureFactsBuilder admits proven Copy immutable module storage values") {
  auto result = buildSignatures(R"zom(class RecoveryOwner {}
import core::marker::{Copy};
struct Pair { a: i32, b: bool }
enum Choice { Small, Large }
const scalar: i32 = 1;
const pair_value: Pair = Pair { a: 2, b: true };
const choice_value: Choice = Choice::Large;
const array_value: [Pair; 2] = [Pair { a: 1, b: false }, Pair { a: 2, b: true }];
let immutable_scalar: i32 = 3;
let immutable_pair: Pair = Pair { a: 4, b: true };
let immutable_choice: Choice = Choice::Small;
let immutable_array: [i32; 2] = [1, 2];
)zom"_zc,
                                true);
  ZC_EXPECT(result.is<VerifiedSignatureFacts>());
}

// Immutable module storage (`const` and immutable `let`) shares the Copy/no-drop
// gate with mutable module storage: a static-lifetime value is never dropped.
ZC_TEST("SignatureFactsBuilder rejects non-Copy, Linear, deinit and drop immutable storage") {
  const auto storageExpected = SignatureSourceDiagnostic::ModuleStorageTypeUnsupported;
  expectSignatureDiagnosticsRepeated(R"zom(class RecoveryOwner {}
import core::marker::{Copy, Linear};
struct CellNegCopy { value: i32 }
impl !Copy for CellNegCopy;
struct CellLinear { value: i32 }
unsafe impl Linear for CellLinear;
struct Holder { cell: CellNegCopy }
struct Managed { value: i32, deinit() {} }
let explicit_neg_copy: CellNegCopy = CellNegCopy { value: 3 };
let explicit_linear: CellLinear = CellLinear { value: 3 };
let holder: Holder = Holder { cell: CellNegCopy { value: 3 } };
let managed: Managed = Managed { value: 3 };
let array_neg_copy: [CellNegCopy; 2] = [CellNegCopy { value: 1 }, CellNegCopy { value: 2 }];
let inferred_neg_copy = CellNegCopy { value: 3 };
let inferred_linear = CellLinear { value: 7 };
let inferred_managed = Managed { value: 3 };
let inferred_neg_copy_array = [CellNegCopy { value: 1 }, CellNegCopy { value: 2 }];
const const_neg_copy: CellNegCopy = CellNegCopy { value: 3 };
const const_linear: CellLinear = CellLinear { value: 3 };
const const_holder: Holder = Holder { cell: CellNegCopy { value: 3 } };
const const_managed: Managed = Managed { value: 3 };
const const_array_linear: [CellLinear; 1] = [CellLinear { value: 1 }];
const const_inferred_neg_copy = CellNegCopy { value: 3 };
)zom"_zc,
                                     storageExpected, 15, true);
}

ZC_TEST("SignatureFactsBuilder rejects exported mutable module storage") {
  const auto exportExpected = SignatureSourceDiagnostic::MutableGlobalAcrossTasks;
  expectSignatureDiagnostics(
      "class RecoveryOwner {}\nmut counter: i32 = 1;\nexport { counter };\n"_zc,
      zc::arrayPtr(exportExpected), true);
}

}  // namespace
}  // namespace zomlang::compiler::checker::signature
