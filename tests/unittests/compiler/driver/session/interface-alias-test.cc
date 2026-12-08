// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.

#include "tests/unittests/compiler/checker/checker-authority-test-fixture.h"

namespace zomlang::compiler::driver {
namespace {

namespace fixture = tests::checker_fixture;

constexpr auto dependency = R"zom(module child;
export interface Behavior<T, U> { type Item; }
export alias Defaulted<T = i32, U = T> = Behavior<T, U>;
export alias Chained<T = i32> = Defaulted<T>;
export interface DefaultBehavior<T = i32> { type Item; }
export interface BaseMark {}
export alias Mark = BaseMark;
export alias Number = i32;
interface PrivateMark {}
export interface PublicMark : PrivateMark {}
export alias MarkerOf<T = PrivateMark, U = T> = U;
)zom"_zc;

class InterfaceAliasSession final {
public:
  explicit InterfaceAliasSession(zc::StringPtr source) {
    auto registry = fixture::targetRegistry();
    auto input = VerifiedPackageSessionInput::from(
        fixture::compilationRequest(registry), fixture::verifiedTargetSelection(registry),
        fixture::verifiedTargetSelection(registry),
        fixture::resolution(session.getPackageResolutionMemoryResource(), source),
        fixture::resolvedSnapshots(source, dependency));
    ZC_REQUIRE(input != zc::none);
    ZC_REQUIRE(session.installVerifiedPackageInput(zc::mv(ZC_REQUIRE_NONNULL(input))));
    core_library_test::installCoreSources(session);
    const auto roots = session.getFinalizedCompilationRoots();
    ZC_REQUIRE(roots.size() == 1);
    ZC_REQUIRE(session.addVerifiedPackageRoot(roots[0]) != zc::none);
    ZC_REQUIRE(session.parseSources());
    ZC_REQUIRE(session.bindSources());
  }

  void expectRejected(zc::ArrayPtr<const diagnostics::DiagID> expected) {
    ZC_EXPECT(!session.checkSources());
    ZC_EXPECT(session.getIncidents().empty());
    ZC_REQUIRE(session.finalizeDiagnostics());
    const auto diagnostics =
        ZC_REQUIRE_NONNULL(session.getDiagnostics()).authoritative().diagnostics();
    ZC_REQUIRE(diagnostics.size() == expected.size());
    for (const auto code : expected) {
      size_t emitted = 0;
      size_t required = 0;
      for (const auto& diagnostic : diagnostics) {
        if (diagnostic.code() == code) ++emitted;
      }
      for (const auto requested : expected) {
        if (requested == code) ++required;
      }
      ZC_EXPECT(emitted == required);
    }
  }

private:
  identity::SemanticContextFactory factory;
  basic::LangOptions languageOptions;
  basic::CompilerOptions compilerOptions;

public:
  CompilerSession session{factory, languageOptions, compilerOptions};
};

ZC_TEST("CompilerSession normalizes imported interface aliases in signatures and impl heads") {
  InterfaceAliasSession fixture(R"zom(import app::child as lib;
interface QualifiedChild : lib::Defaulted<i64> {}
interface RootedChild : ::app::child::Behavior<i32, i32> {}
interface RelativeChild : child::Behavior<i32, i32> {}
interface DefaultChild : lib::DefaultBehavior {}
interface ItemSource<T> {
    type Item: lib::Chained<T>;
    type Shadow<T>: lib::Chained<T>;
}
interface WhereTarget { type Output; }
struct Local {}
impl lib::Chained for Local { type Item = i32; }
impl WhereTarget for Local where Local: lib::Chained { type Output = i32; }
fn bounded<T: lib::Chained>() -> i32 { return 0; }
fn constrained<T>() -> i32 where T: lib::Chained { return 0; }
fn erase(aliased: dyn lib::Chained<Item = i32> + lib::Mark,
         direct: dyn lib::Behavior<i32, i32><Item = i32> + lib::BaseMark) -> i32 { return 0; }
)zom"_zc);
  ZC_EXPECT(fixture.session.checkSources());
  ZC_EXPECT(!fixture.session.hasDiagnosticErrors());
  ZC_EXPECT(fixture.session.getIncidents().empty());
  bool comparedExistentials = false;
  for (const auto& facts : fixture.session.getVerifiedSignatureFacts()) {
    for (const auto& signature : facts.signatures()) {
      const auto& payload = signature.payload.variant();
      if (!payload.is<checker::signature::CallableSignature>()) continue;
      const auto& callable = payload.get<checker::signature::CallableSignature>();
      if (callable.parameters.size() != 2) continue;
      const auto store = fixture.session.getSemanticTypeStore();
      if (store == zc::none) continue;
      const auto lookup = ZC_ASSERT_NONNULL(store).get(callable.parameters[0].type);
      if (!lookup.is<type::SemanticTypeLookup>() ||
          !lookup.get<type::SemanticTypeLookup>()
               .data()
               .is<type::semantic::ExistentialTypeData>()) {
        continue;
      }
      ZC_EXPECT(callable.parameters[0].type == callable.parameters[1].type);
      comparedExistentials = true;
    }
  }
  ZC_EXPECT(comparedExistentials);
}

ZC_TEST("CompilerSession normalizes selected interface and marker aliases") {
  InterfaceAliasSession fixture(R"zom(import app::child::{Chained as Selected, Mark, PublicMark};
interface SelectedChild : Selected {}
interface MarkerChild : Mark + PublicMark {}
interface ItemSource { type Item: Selected; }
fn bounded<T: Selected + MarkerChild>() -> i32 { return 0; }
fn erase(value: dyn Selected<Item = i32> + MarkerChild) -> i32 { return 0; }
)zom"_zc);
  ZC_EXPECT(fixture.session.checkSources());
  ZC_EXPECT(!fixture.session.hasDiagnosticErrors());
  ZC_EXPECT(fixture.session.getIncidents().empty());
}

ZC_TEST("CompilerSession propagates closed markers through imported heritage and aliases") {
  InterfaceAliasSession fixture(R"zom(import app::child as lib;
interface ChildMark : lib::Mark {}
interface DefaultMark : lib::MarkerOf {}
interface ExplicitMark : lib::MarkerOf<ChildMark> {}
interface GrandchildMark : ExplicitMark + DefaultMark + lib::PublicMark {}
alias Marker<T = i32> = GrandchildMark;
interface Draw { fn draw(this); }
struct Local {}
struct Other {}
unsafe impl Marker for Local;
impl !Marker for Other;
fn accept(value: dyn Draw + Marker) -> i32 { return 0; }
)zom"_zc);
  ZC_EXPECT(fixture.session.checkSources());
  ZC_EXPECT(!fixture.session.hasDiagnosticErrors());
  ZC_EXPECT(fixture.session.getIncidents().empty());
}

ZC_TEST("CompilerSession propagates behavior through imported heritage") {
  InterfaceAliasSession fixture(R"zom(import app::child as lib;
interface Child : lib::Chained {}
interface Draw { fn draw(this); }
alias Invalid = dyn Draw + Child;
)zom"_zc);
  const diagnostics::DiagID expected[] = {diagnostics::DiagID::DynMarkerNotMarkerInterface};
  fixture.expectRejected(zc::arrayPtr(expected));
}

ZC_TEST("CompilerSession checks imported heritage authorization, identity and arity") {
  InterfaceAliasSession fixture(R"zom(import app::child as lib;
interface Private : lib::PrivateMark {}
interface NotImported : Defaulted {}
interface NonInterface : lib::Number {}
interface Duplicate : lib::Chained + ::app::child::Behavior<i32, i32> {}
interface AliasArity : lib::Defaulted<i32, i32, i32> {}
interface DirectArity : lib::Behavior<i32> {}
)zom"_zc);
  const diagnostics::DiagID expected[] = {diagnostics::DiagID::HeritageParentNotFound,
                                          diagnostics::DiagID::HeritageParentNotFound,
                                          diagnostics::DiagID::HeritageParentNotInterface,
                                          diagnostics::DiagID::HeritageDuplicateParent,
                                          diagnostics::DiagID::ExplicitTypeArgumentCountMismatch,
                                          diagnostics::DiagID::ExplicitTypeArgumentCountMismatch};
  fixture.expectRejected(zc::arrayPtr(expected));
}

ZC_TEST("CompilerSession checks argument types for authorized imported heritage") {
  InterfaceAliasSession fixture(R"zom(import app::child as lib;
interface Bad : lib::Chained<Unknown> {}
)zom"_zc);
  const diagnostics::DiagID expected[] = {diagnostics::DiagID::TypeNameUnresolved};
  fixture.expectRejected(zc::arrayPtr(expected));
}

}  // namespace
}  // namespace zomlang::compiler::driver
