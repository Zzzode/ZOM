// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "compiler/checker/checker-identity-authority.h"
#include "compiler/checker/facts/signature-facts.h"
#include "compiler/lir/mir-to-lir.h"
#include "compiler/lir/verify/lir-verifier.h"
#include "compiler/mir/built-mir.h"
#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::checker::signature {
namespace {

namespace fixture = tests::checker_fixture;
using diagnostics::DiagID;
using type::semantic::PrimitiveKind;

class ProjectionSession final {
public:
  explicit ProjectionSession(zc::StringPtr source, zc::StringPtr child = {}) {
    auto registry = fixture::targetRegistry();
    auto input = driver::VerifiedPackageSessionInput::from(
        fixture::compilationRequest(registry), fixture::verifiedTargetSelection(registry),
        fixture::verifiedTargetSelection(registry),
        fixture::resolution(session.getPackageResolutionMemoryResource(), source),
        fixture::resolvedSnapshots(source, child));
    ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(ZC_REQUIRE_NONNULL(input))));
    driver::core_library_test::installCoreSources(session);
    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
  }

  void check() {
    const bool succeeded = session.checkSources();
    ZC_EXPECT(session.getIncidents().empty());
    ZC_REQUIRE(session.finalizeDiagnostics());
    const auto& diagnostics = ZC_REQUIRE_NONNULL(session.getDiagnostics());
    for (const auto& diagnostic : diagnostics.authoritative().diagnostics()) {
      ZC_EXPECT(succeeded, "unexpected diagnostic", static_cast<unsigned>(diagnostic.code()),
                diagnostic.arguments());
    }
    ZC_REQUIRE(succeeded);
    ZC_EXPECT(diagnostics.authoritative().diagnostics().size() == 0);
    identities = session.materializeCheckerIdentityAuthority();
    ZC_REQUIRE(identities != zc::none);
  }

  zc::ArrayPtr<const diagnostics::ResolvedDiagnostic> reject() {
    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(session.getIncidents().empty());
    ZC_REQUIRE(session.finalizeDiagnostics());
    const auto& diagnostics = ZC_REQUIRE_NONNULL(session.getDiagnostics());
    ZC_REQUIRE(diagnostics.hasErrors());
    return diagnostics.authoritative().diagnostics();
  }

  const SemanticSignature& signature(zc::StringPtr name) const {
    const auto& authority = ZC_REQUIRE_NONNULL(identities);
    for (const auto& facts : session.getVerifiedSignatureFacts()) {
      for (const auto& signature : facts.signatures()) {
        const auto definition = authority.definition(signature.definition);
        if (ZC_REQUIRE_NONNULL(definition).record().name() == name) return signature;
      }
    }
    ZC_FAIL_REQUIRE("missing signature", name);
  }

  void expectPrimitive(identity::SemanticTypeId type, PrimitiveKind kind) const {
    const auto store = session.getSemanticTypeStore();
    const auto lookup = ZC_REQUIRE_NONNULL(store).get(type);
    ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    ZC_REQUIRE(data.is<type::semantic::PrimitiveTypeData>());
    ZC_EXPECT(data.get<type::semantic::PrimitiveTypeData>().kind == kind);
  }

  identity::SemanticTypeId aliasTarget(zc::StringPtr name) const {
    const auto& payload = signature(name).payload.variant();
    ZC_REQUIRE(payload.is<TypeAliasSignature>());
    return payload.get<TypeAliasSignature>().target;
  }

  void expectAlias(zc::StringPtr name, PrimitiveKind kind) const {
    expectPrimitive(aliasTarget(name), kind);
  }

private:
  identity::SemanticContextFactory factory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;

public:
  driver::CompilerSession session{factory, languageOptions, compilerOptions};

private:
  zc::Maybe<CheckerIdentityAuthority> identities;
};

size_t countCode(zc::ArrayPtr<const diagnostics::ResolvedDiagnostic> diagnostics, DiagID code) {
  size_t count = 0;
  for (const auto& diagnostic : diagnostics) {
    if (diagnostic.code() == code) ++count;
  }
  return count;
}

ZC_TEST("AssociatedProjection selects the qualified impl and expands type and interface aliases") {
  ProjectionSession fixture(
      "interface Iterator { type Item; type Caf\xC3\xA9; }\n"
      "interface Stream { type Item; }\n"
      "struct Box {}\n"
      "impl Iterator for Box { type Item = i32; type Cafe\xCC\x81 = u64; }\n"
      "impl Stream for Box { type Item = str; }\n"
      "alias BoxAlias = Box;\n"
      "alias B\xC3\xB3x = Box;\n"
      "alias IteratorAlias = Iterator;\n"
      "alias IterItem = <BoxAlias as IteratorAlias>::Item;\n"
      "alias StreamItem = <Box as Stream>::Item;\n"
      "alias NormalizedName = <Box as Iterator>::Caf\xC3\xA9;\n"
      "alias NormalizedPrefix = Bo\xCC\x81x::Caf\xC3\xA9;\n"_zc);
  fixture.check();
  fixture.expectAlias("IterItem"_zc, PrimitiveKind::I32);
  fixture.expectAlias("StreamItem"_zc, PrimitiveKind::Str);
  fixture.expectAlias("NormalizedName"_zc, PrimitiveKind::U64);
  fixture.expectAlias("NormalizedPrefix"_zc, PrimitiveKind::U64);
}

ZC_TEST("AssociatedProjection substitutes a generic impl self and interface arguments") {
  ProjectionSession fixture(R"zom(
interface Iterator { type Item; }
interface Convert<T> { type Output; }
struct Wrap<T> { value: T, }
impl<T> Iterator for Wrap<T> { type Item = T; }
impl<T> Convert<T> for Wrap<T> { type Output = T; }
impl Iterator for i32 { type Item = u64; }
struct Box {}
impl Convert<i64> for Box { type Output = i64; }
struct InterfaceOnly {}
impl<T> Convert<T> for InterfaceOnly { type Output = T; }
alias Qualified = <Wrap<i32> as Iterator>::Item;
alias Unqualified = Wrap<i32>::Item;
alias Unified = <Wrap<i64> as Convert<i64>>::Output;
alias InterfaceArgument = <Box as Convert<i64>>::Output;
alias InferredInterfaceArgument = <InterfaceOnly as Convert<u16>>::Output;
alias Primitive = i32::Item;
alias Identity<T> = T;
alias CompactAlias = Identity<<Wrap<bool> as Iterator>::Item>;
alias CompactNominal = <Wrap<<Wrap<i32> as Iterator>::Item> as Iterator>::Item;
alias CompactInterface = <InterfaceOnly as Convert<<Wrap<i32> as Iterator>::Item>>::Output;
)zom"_zc);
  fixture.check();
  fixture.expectAlias("Qualified"_zc, PrimitiveKind::I32);
  fixture.expectAlias("Unqualified"_zc, PrimitiveKind::I32);
  fixture.expectAlias("Unified"_zc, PrimitiveKind::I64);
  fixture.expectAlias("InterfaceArgument"_zc, PrimitiveKind::I64);
  fixture.expectAlias("InferredInterfaceArgument"_zc, PrimitiveKind::U16);
  fixture.expectAlias("Primitive"_zc, PrimitiveKind::U64);
  fixture.expectAlias("CompactAlias"_zc, PrimitiveKind::Bool);
  fixture.expectAlias("CompactNominal"_zc, PrimitiveKind::I32);
  fixture.expectAlias("CompactInterface"_zc, PrimitiveKind::I32);
}

ZC_TEST("AssociatedProjection matches structural and canonical interface arguments") {
  ProjectionSession fixture(R"zom(
interface Shape<T> { type Item; }
struct Subject {}
impl<T> Shape<fn(T) -> T> for Subject { type Item = T; }
alias ObjectArg<T> = { right?: bool, left: T };
impl<T> Shape<ObjectArg<T>> for Subject { type Item = T; }
impl Shape<str | bool> for Subject { type Item = i32; }
alias FunctionMember = <Subject as Shape<fn(i64) -> i64>>::Item;
alias ObjectMember = <Subject as Shape<{ left: u64, right?: bool }>>::Item;
alias UnionMember = <Subject as Shape<bool | str>>::Item;
)zom"_zc);
  fixture.check();
  fixture.expectAlias("FunctionMember"_zc, PrimitiveKind::I64);
  fixture.expectAlias("ObjectMember"_zc, PrimitiveKind::U64);
  fixture.expectAlias("UnionMember"_zc, PrimitiveKind::I32);
}

ZC_TEST("AssociatedProjection preserves a structural interface argument in either spelling") {
  ProjectionSession fixture(R"zom(
interface Inspect { fn inspect(this); }
interface Defaulted<T> { type Item = T; }
struct Collector {}
alias Payload = ([i32; 2], i32[], [i32], &i32, *const i32, (i64, bool), bool | str, dyn Inspect);
impl Defaulted<Payload> for Collector {}
alias Qualified = <Collector as Defaulted<Payload>>::Item;
alias Unqualified = Collector::Item;
)zom"_zc);
  fixture.check();
  const auto payload = fixture.aliasTarget("Payload"_zc);
  ZC_EXPECT(fixture.aliasTarget("Qualified"_zc) == payload);
  ZC_EXPECT(fixture.aliasTarget("Unqualified"_zc) == payload);
}

ZC_TEST("AssociatedProjection accepts compact arguments in bounds, impls, and dyn principals") {
  ProjectionSession fixture(R"zom(
interface Read { type Item; }
struct Box {}
impl Read for Box { type Item = i32; }
interface Convert<T> { type Output = T; }
impl Convert<<Box as Read>::Item> for Box {}
fn constrained<T: Convert<<Box as Read>::Item>>() -> i32 { return 0; }
alias Dynamic = dyn Convert<<Box as Read>::Item><Output = i32>;
alias Projected = <Box as Convert<i32>>::Output;
)zom"_zc);
  fixture.check();
  fixture.expectAlias("Projected"_zc, PrimitiveKind::I32);
}

ZC_TEST("AssociatedProjection expands defaults, nested projections and a concrete impl Self") {
  ProjectionSession fixture(R"zom(
interface First<T = i32> { type Item = T; }
interface FirstChild : First<Inner> {}
interface FirstGrandchild : FirstChild {}
interface Second {
    type Out;
    type Unqualified;
    type Qualified;
}
struct Outer {}
struct Inner {}
impl First<Inner> for Outer {}
impl FirstChild for Outer {}
impl FirstGrandchild for Outer {}
impl Second for Inner {
    type Out = bool;
    type Unqualified = Self::Out;
    type Qualified = <Self as Second>::Out;
}
impl First for Inner {}
alias Nested = <<Outer as FirstGrandchild>::Item as Second>::Out;
alias Defaulted = <Inner as First>::Item;
alias BareSelf = <Inner as Second>::Unqualified;
alias QualifiedSelf = <Inner as Second>::Qualified;
)zom"_zc);
  fixture.check();
  fixture.expectAlias("Nested"_zc, PrimitiveKind::Bool);
  fixture.expectAlias("Defaulted"_zc, PrimitiveKind::I32);
  fixture.expectAlias("BareSelf"_zc, PrimitiveKind::Bool);
  fixture.expectAlias("QualifiedSelf"_zc, PrimitiveKind::Bool);
}

ZC_TEST("AssociatedProjection publishes normalized fields, signatures, HIR, MIR and LIR") {
  ProjectionSession fixture(R"zom(
interface Iterator { type Item; }
struct Box {}
impl Iterator for Box { type Item = i32; }
struct ProjectedField { output: Box::Item, }
fn projectedParameter(value: Box::Item) -> <Box as Iterator>::Item { return value; }
fn qualifiedBody() -> i32 {
    let value: <Box as Iterator>::Item = 1;
    return value;
}
fn unqualifiedBody() -> i32 {
    let value: Box::Item = 2;
    return value;
}
)zom"_zc);
  fixture.check();
  const auto& field = fixture.signature("output"_zc).payload.variant();
  ZC_REQUIRE(field.is<ValueSignature>());
  fixture.expectPrimitive(field.get<ValueSignature>().type, PrimitiveKind::I32);

  const auto& function = fixture.signature("projectedParameter"_zc);
  ZC_REQUIRE(function.payload.variant().is<CallableSignature>());
  const auto& callable = function.payload.variant().get<CallableSignature>();
  ZC_REQUIRE(callable.parameters.size() == 1);
  fixture.expectPrimitive(callable.success, PrimitiveKind::I32);
  ZC_EXPECT(callable.parameters[0].type == callable.success);

  ZC_EXPECT(fixture.session.getVerifiedHirModules().size() == 1);
  ZC_EXPECT(fixture.session.getVerifiedExecutableMirModules().size() == 1);
  const auto mirModules = fixture.session.getOwnershipCheckedMirModules();
  ZC_REQUIRE(mirModules.size() == 1);
  const auto functions = mirModules[0].builtMir().functions();
  size_t localCount = 0;
  for (const auto& body : functions) {
    for (const auto& local : body.locals) {
      if (local.kind != mir::MirLocalKind::UserLocal) continue;
      ZC_EXPECT(local.type == callable.success);
      ++localCount;
    }
  }
  ZC_EXPECT(localCount == 2);

  const auto store = fixture.session.getSemanticTypeStore();
  auto lowered = lir::MirToLirLowering::lowerModule(
      functions, ZC_REQUIRE_NONNULL(store), zc::none, {},
      lir::LoweringMetadata{fixture.session.getVerifiedSignatureFacts(), zc::none, zc::none});
  if (lowered.is<lir::UnsupportedFeature>()) {
    ZC_FAIL_REQUIRE("projection MIR rejected by LIR lowering",
                    lowered.get<lir::UnsupportedFeature>().reason);
  }
  ZC_REQUIRE(lowered.is<lir::Module>());
  ZC_EXPECT(lir::LirStructuralVerifier::verify(lowered.get<lir::Module>()) == zc::none);
}

constexpr auto kDependency = R"zom(module child;
export interface Iterator { type Item; }
export struct Box {}
impl Iterator for Box { type Item = i32; }
export struct ImportedWrap<T> { value: T, }
impl<T> Iterator for ImportedWrap<T> { type Item = T; }
export interface Mapper<T = i64> { type Output = T; }
)zom"_zc;

ZC_TEST("AssociatedProjection resolves imported impls and local impls of imported interfaces") {
  ProjectionSession fixture(R"zom(
import app::child as lib;
struct Local {}
impl lib::Mapper for Local {}
alias ImportedQualified = <lib::Box as lib::Iterator>::Item;
alias ImportedUnqualified = lib::Box::Item;
alias ImportedGeneric = lib::ImportedWrap<i64>::Item;
alias LocalQualified = <Local as lib::Mapper>::Output;
)zom"_zc,
                            kDependency);
  fixture.check();
  fixture.expectAlias("ImportedQualified"_zc, PrimitiveKind::I32);
  fixture.expectAlias("ImportedUnqualified"_zc, PrimitiveKind::I32);
  fixture.expectAlias("ImportedGeneric"_zc, PrimitiveKind::I64);
  fixture.expectAlias("LocalQualified"_zc, PrimitiveKind::I64);
}

ZC_TEST("AssociatedProjection finds an imported interface through a public type alias") {
  ProjectionSession fixture(R"zom(
import app::child as lib;
alias Qualified = <lib::Box as lib::Public>::Item;
alias Unqualified = lib::Box::Item;
)zom"_zc,
                            R"zom(module child;
interface Private { type Item; }
export alias Public = Private;
export struct Box {}
impl Private for Box { type Item = i32; }
)zom"_zc);
  fixture.check();
  fixture.expectAlias("Qualified"_zc, PrimitiveKind::I32);
  fixture.expectAlias("Unqualified"_zc, PrimitiveKind::I32);
}

ZC_TEST("AssociatedProjection diagnoses a missing impl for an imported interface") {
  ProjectionSession fixture(R"zom(
import app::child as lib;
struct Local {}
alias Missing = <Local as lib::Iterator>::Item;
)zom"_zc,
                            kDependency);
  auto diagnostics = fixture.reject();
  ZC_REQUIRE(diagnostics.size() == 1);
  ZC_EXPECT(diagnostics[0].code() == DiagID::NoAssociatedTypeProjection);
  const auto arguments = diagnostics[0].arguments();
  ZC_REQUIRE(arguments.size() == 2);
  ZC_EXPECT(arguments[0] == "app::child::Iterator::Item"_zc);
  ZC_EXPECT(arguments[1] == "app::Local"_zc);
}

ZC_TEST("AssociatedProjection does not consider impls in an unimported module") {
  ProjectionSession fixture(R"zom(
export interface Iterator { type Item; }
export struct Local {}
alias Missing = <Local as Iterator>::Item;
)zom"_zc,
                            R"zom(module child;
import app::{Iterator, Local};
impl Iterator for Local { type Item = i32; }
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_EXPECT(countCode(diagnostics, DiagID::NoAssociatedTypeProjection) == 1);
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeNameUnresolved) == 0);
}

ZC_TEST("AssociatedProjection keeps support-only interface impls out of unqualified lookup") {
  ProjectionSession fixture(R"zom(
import app::child as lib;
alias Hidden = lib::Box::Item;
)zom"_zc,
                            R"zom(module child;
interface Private { type Item; }
export interface Public : Private {}
export struct Box {}
impl Private for Box { type Item = i32; }
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_REQUIRE(diagnostics.size() == 1);
  ZC_EXPECT(diagnostics[0].code() == DiagID::MemberNotFound);
}

ZC_TEST("AssociatedProjection diagnoses a missing binding and an ambiguous unqualified lookup") {
  ProjectionSession fixture(R"zom(
interface Iterator { type Item; }
interface Stream { type Item; }
interface Unfilled { type Element; }
struct Box {}
struct Empty {}
impl Iterator for Box { type Item = i32; }
impl Stream for Box { type Item = str; }
impl Unfilled for Empty {}
alias Missing = <Empty as Unfilled>::Element;
alias Ambiguous = Box::Item;
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_EXPECT(countCode(diagnostics, DiagID::NoAssociatedTypeProjection) == 1);
  ZC_EXPECT(countCode(diagnostics, DiagID::AmbiguousAssociatedTypeProjection) == 1);
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeNameUnresolved) == 0);
  for (const auto& diagnostic : diagnostics) {
    if (diagnostic.code() != DiagID::AmbiguousAssociatedTypeProjection) continue;
    const auto related = diagnostic.related();
    ZC_REQUIRE(related.size() == 2);
    for (const auto& candidate : related) {
      ZC_EXPECT(candidate.code == DiagID::AssociatedTypeCandidateHere);
    }
  }
}

ZC_TEST("AssociatedProjection reports RFC diagnostics for invalid local annotations") {
  ProjectionSession fixture(R"zom(
interface Iterator { type Item; }
interface Stream { type Item; }
struct Box {}
struct Empty {}
impl Iterator for Box { type Item = i32; }
impl Stream for Box { type Item = str; }
fn missing() -> i32 {
    let value: <Empty as Iterator>::Item = 1;
    return value;
}
fn ambiguous() -> i32 {
    let value: Box::Item = 1;
    return value;
}
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_EXPECT(countCode(diagnostics, DiagID::NoAssociatedTypeProjection) == 1);
  ZC_EXPECT(countCode(diagnostics, DiagID::AmbiguousAssociatedTypeProjection) == 1);
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeNameUnresolved) == 0);
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeExpressionSemanticsUnavailable) == 0);
}

ZC_TEST(
    "AssociatedProjection rejects generic qualified and unqualified types without name errors") {
  ProjectionSession fixture(R"zom(
interface Iterator { type Item; }
alias Qualified<T: Iterator> = <T as Iterator>::Item;
alias Unqualified<T: Iterator> = T::Item;
fn unsupported<T: Iterator>(value: T::Item) -> i32 { return 0; }
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeExpressionSemanticsUnavailable) == 3);
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeNameUnresolved) == 0);
}

ZC_TEST("AssociatedProjection leaves dotted type paths on ordinary lookup") {
  ProjectionSession fixture(R"zom(
interface Indexed {
    type Output;
    fn index(idx: i32) -> Self.Output;
}
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeNameUnresolved) == 1);
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeExpressionSemanticsUnavailable) == 0);
}

ZC_TEST("AssociatedProjection rejects direct and alias-mediated projection cycles") {
  ProjectionSession fixture(R"zom(
interface Recursive { type Direct; type Indirect; }
struct Box {}
impl Recursive for Box {
    type Direct = <Box as Recursive>::Direct;
    type Indirect = ThroughAlias;
}
alias ThroughAlias = Box::Indirect;
alias Bad = Box::Direct;
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_EXPECT(countCode(diagnostics, DiagID::RecursiveTypeAliasCycle) >= 2);
}

ZC_TEST("AssociatedProjection rejects a cycle through an impl head") {
  ProjectionSession fixture(R"zom(
interface Iterator { type Item; }
struct Box {}
alias Alias = <Box as Iterator>::Item;
impl Iterator for Alias { type Item = i32; }
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_EXPECT(countCode(diagnostics, DiagID::RecursiveTypeAliasCycle) >= 1);
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeNameUnresolved) == 0);
}

ZC_TEST("AssociatedProjection rejects conflicting impl parameter inferences") {
  ProjectionSession fixture(R"zom(
interface Convert<T> { type Output; }
struct Wrap<T> { value: T, }
impl<T> Convert<T> for Wrap<T> { type Output = T; }
alias ConflictingInference = <Wrap<i32> as Convert<i64>>::Output;
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_REQUIRE(diagnostics.size() == 1);
  ZC_EXPECT(diagnostics[0].code() == DiagID::NoAssociatedTypeProjection);
}

ZC_TEST("AssociatedProjection rejects constrained candidates whose bounds are unsatisfied") {
  ProjectionSession fixture(R"zom(
interface RequiredMarker {}
interface RequiredBehavior { fn run(this); }
interface MarkerBound { type Item; }
interface BehaviorBound { type Output; }
struct Box {}
impl MarkerBound for Box where Box: RequiredMarker { type Item = i32; }
impl BehaviorBound for Box where Box: RequiredBehavior { type Output = i32; }
alias MissingMarker = <Box as MarkerBound>::Item;
alias MissingBehavior = <Box as BehaviorBound>::Output;
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_EXPECT(countCode(diagnostics, DiagID::NoAssociatedTypeProjection) +
                countCode(diagnostics, DiagID::TypeExpressionSemanticsUnavailable) ==
            2);
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeNameUnresolved) == 0);
}

ZC_TEST("AssociatedProjection substitutes concrete Self and interface arguments in a default") {
  ProjectionSession fixture(R"zom(
interface WithSelf<T = bool> { type Item = (Self, T); }
interface WithLiteral { type Pair = (Self, i32); }
struct Box {}
impl WithSelf for Box {}
impl WithLiteral for Box {}
alias Expected = (Box, bool);
alias ExpectedLiteral = (Box, i32);
alias Qualified = <Box as WithSelf>::Item;
alias Unqualified = Box::Item;
alias QualifiedLiteral = <Box as WithLiteral>::Pair;
alias UnqualifiedLiteral = Box::Pair;
)zom"_zc);
  fixture.check();
  const auto expected = fixture.aliasTarget("Expected"_zc);
  ZC_EXPECT(fixture.aliasTarget("Qualified"_zc) == expected);
  ZC_EXPECT(fixture.aliasTarget("Unqualified"_zc) == expected);
  const auto expectedLiteral = fixture.aliasTarget("ExpectedLiteral"_zc);
  ZC_EXPECT(fixture.aliasTarget("QualifiedLiteral"_zc) == expectedLiteral);
  ZC_EXPECT(fixture.aliasTarget("UnqualifiedLiteral"_zc) == expectedLiteral);
}

ZC_TEST("AssociatedProjection substitutes Self in an imported default for both impl origins") {
  ProjectionSession fixture(R"zom(
import app::child as lib;
struct Local {}
impl lib::WithSelf<u8> for Local {}
alias ExpectedLocal = (Local, u8);
alias ExpectedImported = (lib::Box, i64);
alias LocalProjection = <Local as lib::WithSelf<u8>>::Item;
alias ImportedProjection = lib::Box::Item;
alias ExpectedLiteral = (lib::Box, i32);
alias ImportedLiteral = <lib::Box as lib::WithSelf<i64>>::Pair;
)zom"_zc,
                            R"zom(module child;
export interface WithSelf<T> { type Item = (Self, T); type Pair = (Self, i32); }
export struct Box {}
impl WithSelf<i64> for Box {}
)zom"_zc);
  fixture.check();
  ZC_EXPECT(fixture.aliasTarget("LocalProjection"_zc) == fixture.aliasTarget("ExpectedLocal"_zc));
  ZC_EXPECT(fixture.aliasTarget("ImportedProjection"_zc) ==
            fixture.aliasTarget("ExpectedImported"_zc));
  ZC_EXPECT(fixture.aliasTarget("ImportedLiteral"_zc) == fixture.aliasTarget("ExpectedLiteral"_zc));
}

ZC_TEST("AssociatedProjection substitutes generic impl Self through an alias RHS") {
  ProjectionSession fixture(R"zom(
interface Materialize { type Output; }
struct Wrap<T> { value: T, }
alias Pair<T, U> = (T, U);
impl<T> Materialize for Wrap<T> { type Output = Pair<Self, T>; }
alias Expected = (Wrap<i32>, i32);
alias Qualified = <Wrap<i32> as Materialize>::Output;
alias Unqualified = Wrap<i32>::Output;
)zom"_zc);
  fixture.check();
  const auto expected = fixture.aliasTarget("Expected"_zc);
  ZC_EXPECT(fixture.aliasTarget("Qualified"_zc) == expected);
  ZC_EXPECT(fixture.aliasTarget("Unqualified"_zc) == expected);
}

ZC_TEST("AssociatedProjection resolves explicit and default bindings on blanket impls") {
  ProjectionSession fixture(R"zom(
interface Identity { type Output; }
interface Fixed { type Output = i64; }
interface Child : Fixed {}
impl<T> Identity for T { type Output = T; }
impl<T> Fixed for T {}
impl<T> Child for T {}
alias Explicit = <bool as Identity>::Output;
alias Defaulted = <i32 as Fixed>::Output;
alias Inherited = <bool as Child>::Output;
)zom"_zc);
  fixture.check();
  fixture.expectAlias("Explicit"_zc, PrimitiveKind::Bool);
  fixture.expectAlias("Defaulted"_zc, PrimitiveKind::I64);
  fixture.expectAlias("Inherited"_zc, PrimitiveKind::I64);
}

constexpr auto kStructuralProjectionImpls = R"zom(
interface Marker {}
interface Parent<X> { fn read(this); }
interface Reader : Parent<i32> { type Item; }
interface FromDyn<T> { type Element; }
interface FromFunction<T> { type Result; }
struct Wrap<T> { value: T, }
error Fault {}
impl<T> FromDyn<dyn Reader<Item = T> + Marker> for Wrap<T> { type Element = T; }
impl<T> FromFunction<fn(T) -> T raises Fault> for Wrap<T> { type Result = T; }
)zom"_zc;

ZC_TEST(
    "AssociatedProjection matches and materializes existential and fallible function arguments") {
  const auto source = zc::str(kStructuralProjectionImpls, R"zom(
alias QualifiedDyn = <Wrap<i32> as FromDyn<dyn Reader<Item = i32> + Marker>>::Element;
alias UnqualifiedDyn = Wrap<i32>::Element;
alias QualifiedFunction = <Wrap<i64> as FromFunction<fn(i64) -> i64 raises Fault>>::Result;
alias UnqualifiedFunction = Wrap<i64>::Result;
)zom"_zc);
  ProjectionSession fixture(source.asPtr());
  fixture.check();
  fixture.expectAlias("QualifiedDyn"_zc, PrimitiveKind::I32);
  fixture.expectAlias("UnqualifiedDyn"_zc, PrimitiveKind::I32);
  fixture.expectAlias("QualifiedFunction"_zc, PrimitiveKind::I64);
  fixture.expectAlias("UnqualifiedFunction"_zc, PrimitiveKind::I64);
}

ZC_TEST("AssociatedProjection distinguishes existential bindings and raises types") {
  const auto source = zc::str(kStructuralProjectionImpls, R"zom(
interface Different {}
alias WrongMarker = <Wrap<i32> as FromDyn<dyn Reader<Item = i32> + Different>>::Element;
alias WrongItem = <Wrap<i32> as FromDyn<dyn Reader<Item = i64> + Marker>>::Element;
alias MissingRaises = <Wrap<i64> as FromFunction<fn(i64) -> i64>>::Result;
)zom"_zc);
  ProjectionSession fixture(source.asPtr());
  const auto diagnostics = fixture.reject();
  ZC_REQUIRE(diagnostics.size() == 3);
  ZC_EXPECT(countCode(diagnostics, DiagID::NoAssociatedTypeProjection) == 3);
}

ZC_TEST(
    "AssociatedProjection preserves nested interface instantiations in materialized arguments") {
  ProjectionSession fixture(R"zom(
interface TypeFamily<T> { type Value; }
interface Outer<T> { type Item = T; }
struct Wrap<T> {}
struct Box {}
alias Expected = (Wrap<i32>, TypeFamily<i32>, { value: i32 });
impl Outer<Expected> for Box {}
alias Qualified = <Box as Outer<Expected>>::Item;
alias Unqualified = Box::Item;
)zom"_zc);
  fixture.check();
  const auto expected = fixture.aliasTarget("Expected"_zc);
  ZC_EXPECT(fixture.aliasTarget("Qualified"_zc) == expected);
  ZC_EXPECT(fixture.aliasTarget("Unqualified"_zc) == expected);
}

ZC_TEST("AssociatedProjection follows imported generic heritage to the member declaration") {
  ProjectionSession fixture(R"zom(
import app::child as lib;
alias Projected = <lib::Box as lib::Child<i32>>::Item;
)zom"_zc,
                            R"zom(module child;
export interface Parent<T> { type Item = T; }
export interface Child<T> : Parent<T> {}
export struct Box {}
impl Parent<i32> for Box {}
impl Child<i32> for Box {}
)zom"_zc);
  fixture.check();
  fixture.expectAlias("Projected"_zc, PrimitiveKind::I32);
}

ZC_TEST(
    "AssociatedProjection distinguishes missing, constrained, and ambiguous inherited members") {
  ProjectionSession fixture(R"zom(
interface Parent { type Item = i32; }
interface Other { type Item = bool; }
interface Child : Parent {}
interface Predicate {}
interface Conditional : Parent {}
interface Joint : Parent + Other {}
struct Box {}
impl Parent for Box {}
impl Conditional for Box where Box: Predicate {}
alias MissingDerived = <Box as Child>::Item;
alias Unsupported = <Box as Conditional>::Item;
alias AmbiguousDerived = <Box as Joint>::Item;
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_REQUIRE(diagnostics.size() == 3);
  ZC_EXPECT(countCode(diagnostics, DiagID::NoAssociatedTypeProjection) == 1);
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeExpressionSemanticsUnavailable) == 1);
  ZC_EXPECT(countCode(diagnostics, DiagID::AmbiguousAssociatedTypeProjection) == 1);
  for (const auto& diagnostic : diagnostics) {
    if (diagnostic.code() != DiagID::AmbiguousAssociatedTypeProjection) continue;
    const auto related = diagnostic.related();
    ZC_REQUIRE(related.size() == 2);
    ZC_EXPECT(related[0].code == DiagID::AssociatedTypeCandidateHere);
    ZC_EXPECT(related[1].code == DiagID::AssociatedTypeCandidateHere);
  }
}

ZC_TEST("AssociatedProjection diagnoses generic members and absent concrete candidates") {
  ProjectionSession fixture(R"zom(
interface Family { type Member<T>; }
interface Reader { type Available; }
struct Box {}
impl Family for Box {}
alias Qualified = <Box as Family>::Member;
alias Unqualified = Box::Member;
alias Unknown = <Box as Family>::Unknown;
alias Missing = Box::Available;
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_REQUIRE(diagnostics.size() == 4);
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeExpressionSemanticsUnavailable) == 2);
  ZC_EXPECT(countCode(diagnostics, DiagID::MemberNotFound) == 1);
  ZC_EXPECT(countCode(diagnostics, DiagID::NoAssociatedTypeProjection) == 1);
}

ZC_TEST("AssociatedProjection rejects overlapping impls and uninstantiated interface arguments") {
  ProjectionSession fixture(R"zom(
interface Reader<T> { type Item = T; }
struct Box {}
impl<T> Reader<T> for Box {}
impl Reader<i64> for Box {}
alias Ambiguous = <Box as Reader<i64>>::Item;
alias Open<T> = <Box as Reader<T>>::Item;
alias UnknownArguments = Box::Item;
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_REQUIRE(diagnostics.size() == 3);
  ZC_EXPECT(countCode(diagnostics, DiagID::AmbiguousAssociatedTypeProjection) == 1);
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeExpressionSemanticsUnavailable) == 2);
  for (const auto& diagnostic : diagnostics) {
    if (diagnostic.code() != DiagID::AmbiguousAssociatedTypeProjection) continue;
    const auto related = diagnostic.related();
    ZC_REQUIRE(related.size() == 1);
    ZC_EXPECT(related[0].code == DiagID::AssociatedTypeCandidateHere);
  }
}

ZC_TEST("AssociatedProjection cannot expose an unauthorized component of an imported result") {
  ProjectionSession fixture(R"zom(
import app::child as lib;
alias Hidden = <lib::Box as lib::Reader>::Item;
)zom"_zc,
                            R"zom(module child;
export interface Reader { type Item; }
export struct Box {}
struct Hidden {}
impl Reader for Box { type Item = (i32, Hidden); }
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_REQUIRE(diagnostics.size() == 1);
  ZC_EXPECT(diagnostics[0].code() == DiagID::TypeExpressionSemanticsUnavailable);
}

ZC_TEST("AssociatedProjection resolves Self in nominal fields and method signatures") {
  ProjectionSession fixture(R"zom(
interface Owned { type Item; }
struct Box {
    unqualified: Self::Item,
    qualified: <Self as Owned>::Item,
}
class Holder {
    fn choose(this, value: Self::Item) -> <Self as Owned>::Item { return value; }
}
impl Owned for Box { type Item = i32; }
impl Owned for Holder { type Item = bool; }
interface CopyValue {
    type Item;
    fn copyValue(this, value: i32) -> i32;
}
struct Copier {}
impl CopyValue for Copier {
    type Item = i32;
    fn copyValue(this, value: Self::Item) -> <Self as CopyValue>::Item { return value; }
}
)zom"_zc);
  fixture.check();

  for (const auto name : {"unqualified"_zc, "qualified"_zc}) {
    const auto& field = fixture.signature(name).payload.variant();
    ZC_REQUIRE(field.is<ValueSignature>());
    fixture.expectPrimitive(field.get<ValueSignature>().type, PrimitiveKind::I32);
  }
  const auto& method = fixture.signature("choose"_zc).payload.variant();
  ZC_REQUIRE(method.is<CallableSignature>());
  const auto& callable = method.get<CallableSignature>();
  ZC_REQUIRE(callable.parameters.size() == 1);
  fixture.expectPrimitive(callable.success, PrimitiveKind::Bool);
  ZC_EXPECT(callable.parameters[0].type == callable.success);
}

ZC_TEST("AssociatedProjection rejects open nominal Self in both spellings") {
  ProjectionSession fixture(R"zom(
interface Owned { type Item; }
struct Box<T> {
    unqualified: Self::Item,
    qualified: <Self as Owned>::Item,
}
impl<T> Owned for Box<T> { type Item = T; }
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_EXPECT(countCode(diagnostics, DiagID::TypeExpressionSemanticsUnavailable) == 2);
  ZC_EXPECT(diagnostics.size() == 2);
}

ZC_TEST("AssociatedProjection rejects incompatible structural interface arguments") {
  ProjectionSession fixture(R"zom(
interface Shape<T> { type Item; }
struct RefSubject {}
struct PtrSubject {}
struct FixedSubject {}
struct ObjectSubject {}
impl<T> Shape<&T> for RefSubject { type Item = T; }
impl<T> Shape<*const T> for PtrSubject { type Item = T; }
impl<T> Shape<[T; 2]> for FixedSubject { type Item = T; }
alias ObjectInput = { left: i32, right?: bool };
impl Shape<ObjectInput> for ObjectSubject { type Item = i32; }
alias Reference = <RefSubject as Shape<&mut i32>>::Item;
alias Pointer = <PtrSubject as Shape<*mut i32>>::Item;
alias Array = <FixedSubject as Shape<[i32; 3]>>::Item;
alias ObjectArity = <ObjectSubject as Shape<{ left: i32 }>>::Item;
alias ObjectName = <ObjectSubject as Shape<{ left: i32, tail?: bool }>>::Item;
alias ObjectMutability = <ObjectSubject as Shape<{ mut left: i32, right?: bool }>>::Item;
alias ObjectPresence = <ObjectSubject as Shape<{ left: i32, right: bool }>>::Item;
alias ObjectType = <ObjectSubject as Shape<{ left: i64, right?: bool }>>::Item;
)zom"_zc);
  const auto diagnostics = fixture.reject();
  ZC_EXPECT(countCode(diagnostics, DiagID::NoAssociatedTypeProjection) == 8);
  ZC_EXPECT(diagnostics.size() == 8);
}

ZC_TEST("AssociatedProjection preserves canonical intersections in both spellings") {
  ProjectionSession fixture(R"zom(
interface Shape<T> { type Item = T; }
struct Subject {}
interface First { fn first(this); }
interface Second { fn second(this); }
alias Argument = First & Second;
impl Shape<Argument> for Subject {}
alias Qualified = <Subject as Shape<Second & First>>::Item;
alias Unqualified = Subject::Item;
)zom"_zc);
  fixture.check();
  const auto argument = fixture.aliasTarget("Argument"_zc);
  ZC_EXPECT(fixture.aliasTarget("Qualified"_zc) == argument);
  ZC_EXPECT(fixture.aliasTarget("Unqualified"_zc) == argument);
}

}  // namespace
}  // namespace zomlang::compiler::checker::signature
