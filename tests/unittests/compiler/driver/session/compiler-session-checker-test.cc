// Copyright (c) 2025 Zode.Z. All rights reserved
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

#include "tests/unittests/compiler/driver/session/compiler-session-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::driver::session_test {

namespace {

const checker::signature::CallableSignature& userCallableSignature(const CompilerSession& session) {
  const auto facts = session.getVerifiedSignatureFacts();
  ZC_REQUIRE(facts.size() != 0);
  for (const auto& signature : facts.back().signatures()) {
    if (signature.definitionKind != identity::DefinitionKind::Function) continue;
    const auto& payload = signature.payload.variant();
    ZC_REQUIRE(payload.is<checker::signature::CallableSignature>());
    return payload.get<checker::signature::CallableSignature>();
  }
  ZC_FAIL_REQUIRE("missing user callable signature");
}

ZC_TEST("CompilerSessionTest.ImportedTypeNameResolvesInCallableSignature") {
  // A callable parameter type may name a type imported from another module of
  // the same package. Before the imported-signature rail this reported ZOM4120
  // (`cannot find type Kind`), because the binder records node bindings only
  // inside declaration and member bodies and the signature resolver scanned
  // local definitions only.
  auto session =
      packageSession("import app::child::{Kind};\nfn pick(k: Kind) -> i64 { return 0; }\n"_zc,
                     "module child;\nexport enum Kind { Small, Large }\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
}

ZC_TEST("CompilerSessionTest.UnimportedTypeNameStaysUnresolvedInCallableSignature") {
  // The imported-name rail resolves only names an authorized import introduces;
  // a name with no import keeps the ordinary unresolved-name diagnostic.
  auto session = packageSession("fn pick(k: Kind) -> i64 { return 0; }\n"_zc,
                                "module child;\nexport enum Kind { Small, Large }\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeNameUnresolved) == 1);
}

ZC_TEST("CompilerSessionTest.ExpandsSelectedGenericAliasesInSignaturesAndBodies") {
  auto session = packageSession(
      R"zom(import app::child::{Pair as PairOf};
fn inspect(defaulted: PairOf<i32>, explicit: app::child::Pair<i32, i32>,
           rooted: ::app::child::Pair<i32>, canonical: (i32, i32)) -> i32 {
    let local: app::child::Pair<i32> = defaulted;
    let rootedLocal: ::app::child::Pair<i32> = rooted;
    return 0;
}
)zom"_zc,
      "module child;\nexport alias Pair<A, B = A> = (A, B);\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 4);
  for (const auto& parameter : parameters) { ZC_EXPECT(parameter.type == parameters[3].type); }
}

ZC_TEST("CompilerSessionTest.ExpandsGenericAliasesThroughImportedModuleNames") {
  struct ModuleImport final {
    zc::StringPtr declaration;
    zc::StringPtr localName;
  };
  const ModuleImport imports[] = {{"import app::child;\n"_zc, "child"_zc},
                                  {"import app::child as lib;\n"_zc, "lib"_zc}};
  for (const auto& import : imports) {
    auto session =
        packageSession(zc::str(import.declaration, "fn inspect(defaulted: ", import.localName,
                               "::Identity, "
                               "rooted: ::app::child::Identity, canonical: i32) -> i32 {\n"
                               "    let local: ",
                               import.localName,
                               "::Identity<i32> = canonical;\n"
                               "    return local;\n}\n"),
                       "module child;\nexport alias Identity<T = i32> = T;\n"_zc);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_REQUIRE(session->checkSources());
    ZC_EXPECT(!session->hasDiagnosticErrors());
    ZC_EXPECT(session->getIncidents().empty());

    const auto& parameters = userCallableSignature(*session).parameters;
    ZC_REQUIRE(parameters.size() == 3);
    for (const auto& parameter : parameters) { ZC_EXPECT(parameter.type == parameters[2].type); }
  }
}

ZC_TEST("CompilerSessionTest.ImportsGenericAliasTargetsAndDefaultTypeSupport") {
  auto session = packageSession(
      R"zom(import app::child::{Wrapped};
fn inspect(defaulted: Wrapped, explicit: Wrapped<i32>) -> i32 { return 0; }
)zom"_zc,
      R"zom(module child;
struct Box<T> { value: T }
struct Fallback { value: i32 }
export alias Wrapped<T = Fallback> = Box<T>;
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 2);
  const auto& store = ZC_REQUIRE_NONNULL(session->getSemanticTypeStore());
  const auto defaulted = store.get(parameters[0].type);
  const auto explicitType = store.get(parameters[1].type);
  ZC_REQUIRE(defaulted.is<type::SemanticTypeLookup>());
  ZC_REQUIRE(explicitType.is<type::SemanticTypeLookup>());
  const auto& defaultedData = defaulted.get<type::SemanticTypeLookup>().data();
  const auto& explicitData = explicitType.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(defaultedData.is<type::semantic::NominalTypeData>());
  ZC_REQUIRE(explicitData.is<type::semantic::NominalTypeData>());
  const auto& defaultedBox = defaultedData.get<type::semantic::NominalTypeData>();
  const auto& explicitBox = explicitData.get<type::semantic::NominalTypeData>();
  ZC_EXPECT(defaultedBox.definition == explicitBox.definition);
  ZC_REQUIRE(defaultedBox.arguments.size() == 1 && explicitBox.arguments.size() == 1);
  const auto defaultArgument = store.get(defaultedBox.arguments[0]);
  const auto explicitArgument = store.get(explicitBox.arguments[0]);
  ZC_REQUIRE(defaultArgument.is<type::SemanticTypeLookup>());
  ZC_REQUIRE(explicitArgument.is<type::SemanticTypeLookup>());
  ZC_EXPECT(
      defaultArgument.get<type::SemanticTypeLookup>().data().is<type::semantic::NominalTypeData>());
  ZC_EXPECT(explicitArgument.get<type::SemanticTypeLookup>()
                .data()
                .is<type::semantic::PrimitiveTypeData>());
}

ZC_TEST("CompilerSessionTest.ProjectsGenericAliasesThroughFullModuleView") {
  auto session = packageSession("module app = app::child;\n"_zc,
                                R"zom(module child;
export alias Identity<T = i32> = T;
export fn value() -> i32 { return 1; }
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& store = ZC_REQUIRE_NONNULL(session->getSemanticTypeStore());
  size_t aliases = 0;
  size_t functions = 0;
  for (const auto& view : session->getImportedSignatureViews()) {
    for (const auto& module : view.modules()) {
      if (module.origin() != checker::cross_module::SignatureViewOrigin::NamespaceImport) continue;
      for (const auto& signature : module.lookupDefinitions()) {
        if (signature.definitionKind == identity::DefinitionKind::Function) ++functions;
        const auto& payload = signature.payload.variant();
        if (!payload.is<checker::signature::TypeAliasSignature>()) continue;
        ++aliases;
        const auto& alias = payload.get<checker::signature::TypeAliasSignature>();
        ZC_REQUIRE(alias.genericParameters.size() == 1);
        const auto& parameter = alias.genericParameters[0];
        const auto defaultType = store.get(ZC_REQUIRE_NONNULL(parameter.defaultType));
        ZC_REQUIRE(defaultType.is<type::SemanticTypeLookup>());
        const auto& defaultData = defaultType.get<type::SemanticTypeLookup>().data();
        ZC_REQUIRE(defaultData.is<type::semantic::PrimitiveTypeData>());
        ZC_EXPECT(defaultData.get<type::semantic::PrimitiveTypeData>().kind ==
                  type::semantic::PrimitiveKind::I32);
        const auto target = store.get(alias.target);
        ZC_REQUIRE(target.is<type::SemanticTypeLookup>());
        const auto& targetData = target.get<type::SemanticTypeLookup>().data();
        ZC_REQUIRE(targetData.is<type::semantic::TypeParameterTypeData>());
        ZC_EXPECT(targetData.get<type::semantic::TypeParameterTypeData>().parameter ==
                  parameter.parameter);
      }
    }
  }
  ZC_EXPECT(aliases == 1);
  ZC_EXPECT(functions == 1);
}

ZC_TEST("CompilerSessionTest.RejectsUnauthorizedQualifiedTypeAliases") {
  auto session = packageSession(
      R"zom(import app::child::{Selected};
alias UnselectedAlias = app::child::Unselected<i32>;
alias PrivateAlias = ::app::child::Hidden<i32>;
alias UnknownModule = unknown::Selected<i32>;
alias SupportOnly = app::child::Fallback;
)zom"_zc,
      R"zom(module child;
export struct Fallback { value: i32 }
export alias Selected<T = Fallback> = T;
export alias Unselected<T> = T;
alias Hidden<T> = T;
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeNameUnresolved) == 4);
  ZC_EXPECT(diagnosticSize(*session) == 4);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsImportedGenericAliasArityMismatches") {
  auto session = packageSession(
      R"zom(import app::child as lib;
alias Missing = lib::Pair;
alias Extra = lib::Pair<i32, i32, i32>;
)zom"_zc,
      "module child;\nexport alias Pair<A, B = A> = (A, B);\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ExplicitTypeArgumentCountMismatch) == 2);
  ZC_EXPECT(diagnosticSize(*session) == 2);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsInvalidQualifiedAliasUsesInBodies") {
  auto session = packageSession(
      R"zom(import app::child as lib;
fn inspect() -> i32 {
    let privateAlias: lib::Hidden<i32> = 0;
    let extraArgument: lib::Identity<i32, i32> = 0;
    return 0;
}
)zom"_zc,
      "module child;\nexport alias Identity<T> = T;\nalias Hidden<T> = T;\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeNameUnresolved) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ExplicitTypeArgumentCountMismatch) == 1);
  ZC_EXPECT(diagnosticSize(*session) == 2);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.ResolvesImportedDynMarkersInCallableSignatures") {
  auto session = packageSession(
      R"zom(import app::child::{UserMarker};
import core::marker::{Send};
import core::prelude::{Copy, Linear, Sync};
interface I { fn f(this); }
fn inspect(simple: dyn I + UserMarker + Send,
           qualified: dyn I + core::marker::Send + app::child::UserMarker,
           prelude: dyn I + Copy + Linear + Sync) -> dyn I + Copy + Linear + Sync {
    return prelude;
}
)zom"_zc,
      "module child;\nexport interface UserMarker {}\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 3);
  ZC_EXPECT(parameters[0].type == parameters[1].type);
  ZC_EXPECT(parameters[0].type != parameters[2].type);
  const auto store = session->getSemanticTypeStore();
  ZC_REQUIRE(store != zc::none);
  const size_t expectedMarkerCounts[] = {2, 2, 3};
  for (size_t index = 0; index < parameters.size(); ++index) {
    const auto lookup = ZC_REQUIRE_NONNULL(store).get(parameters[index].type);
    ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
    const auto& data = lookup.get<type::SemanticTypeLookup>().data();
    ZC_REQUIRE(data.is<type::semantic::ExistentialTypeData>());
    ZC_EXPECT(data.get<type::semantic::ExistentialTypeData>().markers.size() ==
              expectedMarkerCounts[index]);
  }
}

ZC_TEST("CompilerSessionTest.ResolvesImplicitPreludeDynMarkersToTheirCanonicalIdentities") {
  auto session = packageSession(R"zom(interface I { fn f(this); }
fn inspect(implicit: dyn I + Copy + Linear + Send + Sync,
           qualified: dyn I + core::prelude::Sync + core::prelude::Send
                          + core::prelude::Linear + core::prelude::Copy)
    -> (dyn I + Copy + Linear + Send + Sync,
        dyn I + Copy + Linear + Send + Sync) {
    return (implicit, qualified);
}
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 2);
  ZC_EXPECT(parameters[0].type == parameters[1].type);
  const auto store = session->getSemanticTypeStore();
  const auto lookup = ZC_REQUIRE_NONNULL(store).get(parameters[0].type);
  ZC_REQUIRE(lookup.is<type::SemanticTypeLookup>());
  const auto& data = lookup.get<type::SemanticTypeLookup>().data();
  ZC_REQUIRE(data.is<type::semantic::ExistentialTypeData>());
  ZC_EXPECT(data.get<type::semantic::ExistentialTypeData>().markers.size() == 4);
}

ZC_TEST("CompilerSessionTest.LocalDynMarkerShadowsAnImplicitPreludeMarker") {
  auto session = packageSession(R"zom(interface I { fn f(this); }
interface Copy {}
fn inspect(bare: dyn I + Copy, local: dyn I + app::Copy,
           prelude: dyn I + core::prelude::Copy) -> i32 {
    return 1;
}
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 3);
  ZC_EXPECT(parameters[0].type == parameters[1].type);
  ZC_EXPECT(parameters[0].type != parameters[2].type);
}

ZC_TEST("CompilerSessionTest.ResolvesDynMarkersThroughAnImportedModuleAlias") {
  auto session = packageSession(
      R"zom(import app::child as marks;
interface I { fn f(this); }
fn inspect(throughAlias: dyn I + marks::UserMarker,
           throughModule: dyn I + app::child::UserMarker) -> i32 {
    return 1;
}
)zom"_zc,
      "module child;\nexport interface UserMarker {}\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());

  const auto& parameters = userCallableSignature(*session).parameters;
  ZC_REQUIRE(parameters.size() == 2);
  ZC_EXPECT(parameters[0].type == parameters[1].type);
}

ZC_TEST("CompilerSessionTest.RejectsUnauthorizedDynMarkerNames") {
  auto session = packageSession(
      R"zom(import app::child as marks;
interface I { fn f(this); }
alias Broken = dyn I + UserMarker + app::child::Hidden + marks::Hidden + unknown::UserMarker;
)zom"_zc,
      "module child;\ninterface Hidden {}\nexport interface UserMarker : Hidden {}\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeNameUnresolved) == 4);
  ZC_EXPECT(diagnosticSize(*session) == 4);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsAnImportedBehaviorInterfaceAsADynMarker") {
  auto session = packageSession(
      R"zom(import app::child::{Behavior};
interface I { fn f(this); }
alias Broken = dyn I + Behavior + app::child::Behavior;
)zom"_zc,
      "module child;\nexport interface Behavior { fn f(this); }\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::DynMarkerNotMarkerInterface) == 2);
  ZC_EXPECT(diagnosticSize(*session) == 2);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.CheckerPreflightMaterializesSourceBackedCoreBootstrapInterfaces") {
  auto session = packageSession("let main = 0;\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
}

ZC_TEST("CompilerSessionTest.CheckerPreflightPublishesAnnotatedConstantFacts") {
  auto session = packageSession("const value: i32 = 1;\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
}

ZC_TEST("CompilerSessionTest.LiteralForInLoopPublishesMir") {
  auto session = packageSession(
      "fn entry() -> i32 {\n"
      "  mut sum = 0;\n"
      "  for (let value in [1, 2, 3]) { sum = sum + value; }\n"
      "  return sum;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  const auto modules = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(modules.size() == 1);
  ZC_EXPECT(modules[0].builtMir().functions().size() == 1);
}

ZC_TEST("CompilerSessionTest.ForInLoopOverLocalArrayPublishesMir") {
  auto session = packageSession(
      "fn entry() -> i32 {\n"
      "  mut sum = 0;\n"
      "  let values = [1, 2, 3];\n"
      "  for (let value in values) { sum = sum + value; }\n"
      "  return sum;\n"
      "}\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getIncidents().empty());
  const auto hirModules = session->getVerifiedHirModules();
  ZC_REQUIRE(hirModules.size() == 1);
  ZC_EXPECT(hirModules[0].forInStatements().size() == 1);
  const auto mirModules = session->getOwnershipCheckedMirModules();
  ZC_REQUIRE(mirModules.size() == 1);
  ZC_EXPECT(mirModules[0].builtMir().functions().size() == 1);
}

ZC_TEST("CompilerSessionTest.ErrorPropagateNonUnionUsesCheckerDiagnostic") {
  auto session = packageSession("fn entry(value: i32) -> i32 { return value?!; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ErrorPropagateNonUnion) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 0);
}

ZC_TEST("CompilerSessionTest.ErrorUnwrapNonUnionUsesCheckerDiagnostic") {
  auto session = packageSession("fn entry(value: i32) -> i32 { return value!!; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ErrorUnwrapNonUnion) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 0);
}

ZC_TEST("CompilerSessionTest.RaisingReferenceResidualRejectsDanglingLocal") {
  auto session = packageSession(
      "fn fail_ref(x: &i32) -> i32 raises &i32 { return x; }\n"
      "fn leak() -> i32 raises &i32 {\n"
      "  let local = 42;\n"
      "  return fail_ref(&local)?!;\n"
      "}\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  // The call borrow and the returned residual both escape the local, so the
  // rail reports the same dangling source at the call and at the return.
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::BorrowDoesNotLiveLongEnough) >= 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RaisingReferenceResidualForwardsLiveParameter") {
  auto session = packageSession(
      "fn fail_ref(x: &i32) -> i32 raises &i32 { return x; }\n"
      "fn forward(p: &i32) -> i32 raises &i32 {\n"
      "  return fail_ref(p)?!;\n"
      "}\n"
      "fn entry() -> i32 { return 0; }\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(session->getIncidents().empty());
  ZC_EXPECT(diagnosticSize(*session) == 0);
}

ZC_TEST("CompilerSessionTest.RaisingReferenceResidualAmbiguousSourceIsRejected") {
  auto session = packageSession(
      "fn ambiguous(a: &i32, b: &mut i32) -> i32 raises &i32 { return 0; }\n"
      "fn entry() -> i32 { return 0; }\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::BorrowOutputRegionAmbiguous) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RaisingReferenceResidualHiddenInputIsUnexpressible") {
  auto session = packageSession(
      "fn hidden(x: (&i32, i32)) -> i32 raises &i32 { return 0; }\n"
      "fn entry() -> i32 { return 0; }\n"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::BorrowOutputRegionUnexpressible) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

// A raising body over an arithmetic, comparison, unary, or conditional return
// lowers through the general recursive HIR/MIR path. It must publish the
// canonical carrier without a capability diagnostic or an internal incident.
void expectRaisingReturnLowers(CompilerSession& session) {
  ZC_REQUIRE(session.parseSources());
  ZC_REQUIRE(session.bindSources());
  ZC_REQUIRE(session.checkSources());
  ZC_EXPECT(!session.hasDiagnosticErrors());
  ZC_EXPECT(session.getIncidents().empty());
  ZC_EXPECT(diagnosticCount(session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 0);
  const auto hirModules = session.getVerifiedHirModules();
  ZC_REQUIRE(hirModules.size() == 1);
  const auto mirModules = session.getOwnershipCheckedMirModules();
  ZC_REQUIRE(mirModules.size() == 1);
}

ZC_TEST("CompilerSessionTest.RaisingArithmeticReturnLowers") {
  auto session = packageSession(
      "enum E { Bad(i32) }\n"
      "fn inc(a: i32) -> i32 raises E { return a + 1; }\n"
      "fn entry() -> i32 { return 41; }\n"_zc);
  expectRaisingReturnLowers(*session);
}

ZC_TEST("CompilerSessionTest.RaisingComparisonReturnLowers") {
  auto session = packageSession(
      "enum E { Bad(i32) }\n"
      "fn lt(a: i32, b: i32) -> bool raises E { return a < b; }\n"
      "fn entry() -> i32 { return 41; }\n"_zc);
  expectRaisingReturnLowers(*session);
}

ZC_TEST("CompilerSessionTest.RaisingUnaryReturnLowers") {
  auto session = packageSession(
      "enum E { Bad(i32) }\n"
      "fn neg(a: i32) -> i32 raises E { return -a; }\n"
      "fn entry() -> i32 { return 41; }\n"_zc);
  expectRaisingReturnLowers(*session);
}

ZC_TEST("CompilerSessionTest.RaisingConditionalReturnLowers") {
  auto session = packageSession(
      "enum E { Bad(i32) }\n"
      "fn pick(c: bool) -> i32 raises E { if (c) { return 1; } else { return 2; } }\n"
      "fn entry() -> i32 { return 41; }\n"_zc);
  expectRaisingReturnLowers(*session);
}

ZC_TEST("CompilerSessionTest.ErrorPropagateOrdinaryUnionUsesCheckerDiagnostic") {
  auto session = packageSession("fn entry(value: i32 | bool) -> i32 { return value?!; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ErrorPropagateNonUnion) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.ArrayIndexReturnUsesFunctionBodyUnavailableDiagnostic") {
  auto session = packageSession("fn entry(values: i32[]) -> i32 { return values[0]; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 1);
}

ZC_TEST("CompilerSessionTest.RejectsWrongFixedArrayElementTypeAtTheElement") {
  auto session = packageSession(
      "fn entry() -> i32 { let values: [i32; 2] = [1, true]; return values[0]; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ArrayElementTypeMismatch) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsWrongFixedArrayLiteralLength") {
  auto session =
      packageSession("fn entry() -> i32 { let values: [i32; 2] = [1]; return values[0]; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ConstantArrayLengthMismatch) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsDuplicateStructuralFieldsInTypeAlias") {
  auto session = packageSession("alias Shape = { value: i32, value: bool };\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeAliasTargetUnsupported) == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsZeroDivisorInConstantArithmetic") {
  const zc::StringPtr sources[] = {"fn entry() -> i32 { return 1 / 0; }\n"_zc,
                                   "fn entry() -> i32 { return 1 % 0; }\n"_zc};
  for (const auto source : sources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ConstantArithmeticFailure) == 1);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) ==
              0);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.PublishesGenericFunctionSignature") {
  auto session = packageSession("fn identity<T>(value: i32) -> i32 { return value; }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  const auto facts = session->getVerifiedSignatureFacts();
  ZC_REQUIRE(facts.size() == 1);
  ZC_EXPECT(facts[0].signatures().size() == 1);
  const auto& payload = facts[0].signatures()[0].payload.variant();
  ZC_REQUIRE(payload.is<checker::signature::CallableSignature>());
  ZC_EXPECT(payload.get<checker::signature::CallableSignature>().genericParameters.size() == 1);
  ZC_EXPECT(session->getOwnershipCheckedMirModules().size() == 1);
}

ZC_TEST("CompilerSessionTest.PublishesZeroCaptureClosureSignature") {
  // RFC 0058 Part B0-2: the checker must accept an admitted zero-capture
  // closure at the signature stage for both the `fn` function-expression and
  // paren-arrow lambda spellings. HIR/MIR/LIR lowering of the closure body is
  // a later slice, so checkSources still rejects at the IR stage; the contract
  // here is that no Checker-domain Signature-stage incident is produced, i.e.
  // the closure is no longer drained at signature checking (the pre-B0-2
  // behavior was a Checker/Signature CanonicalCodecMismatch incident).
  const auto expectSignatureStageAccepts = [](zc::StringPtr source) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    session->checkSources();
    for (const auto& incident : session->getIncidents().descriptors()) {
      const bool checkerSignatureFailure =
          incident.domain() == basic::CompilerIncidentDomain::Checker &&
          incident.phase().tag() ==
              static_cast<uint32_t>(checker::signature::CheckerInvariantStage::Signature);
      ZC_EXPECT(!checkerSignatureFailure);
    }
  };
  expectSignatureStageAccepts(
      "fn entry() -> i32 { let f = fn() -> i32 { return 42; }; return f(); }\n"_zc);
  expectSignatureStageAccepts("fn entry() -> i32 { let f = () -> i32 => 42; return f(); }\n"_zc);
}

ZC_TEST("CompilerSessionTest.ReferenceParameterRejectsIntegerClosureArgument") {
  auto session = packageSession(
      "fn entry() -> i32 { let f = fn(n: &i32) -> i32 { return *n; }; "
      "return f(42); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::TypeCheckerTypeMismatch) == 1);
  ZC_EXPECT(session->getIrCapabilityFailureGroups().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.FloatingPointClosureParameter") {
  auto session = packageSession(
      "fn entry() -> f32 { let f = fn(n: f32) -> f32 { return n; }; "
      "return f(1.0); }\n"_zc);

  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(session->getVerifiedHirModules().size() == 1);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsMutableInitializationCyclesAndExportGate") {
  const zc::StringPtr cycleSources[] = {
      "mut a: i32 = a + 1;\nfn main() -> i32 { return 0; }\n"_zc,
      "mut a: i32 = b + 1;\nmut b: i32 = 1;\nfn main() -> i32 { return 0; }\n"_zc,
  };
  for (const auto source : cycleSources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::InitializationDependencyCycle) >= 1);
    ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
  }
  auto exported = packageSession(
      "mut counter: i32 = 1;\nexport { counter };\nfn main() -> i32 { return 0; }\n"_zc);
  ZC_REQUIRE(exported->parseSources());
  ZC_REQUIRE(exported->bindSources());
  ZC_EXPECT(!exported->checkSources());
  ZC_EXPECT(diagnosticCount(*exported, diagnostics::DiagID::MutableGlobalAcrossTasks) == 1);
  ZC_EXPECT(exported->getCheckerInvariantFailures().size() == 0);
}

ZC_TEST("CompilerSessionTest.RejectsImmutableModuleStorageWithDropAndNonCopy") {
  auto session = packageSession(R"zom(import core::marker::{Copy, Linear};
struct Cell { value: i32 }
impl !Copy for Cell;
struct Token { value: i32 }
unsafe impl Linear for Token;
struct Managed { value: i32, deinit() {} }
let cell: Cell = Cell { value: 1 };
const token: Token = Token { value: 2 };
const managed: Managed = Managed { value: 3 };
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 3);
  ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.AllowsNonSyncImmutableModuleReadsInNonTaskCrates") {
  auto session = packageSession(R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let copy = cell;
  let reference = &cell;
  return 0;
}
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 0);
  ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RequiresSyncProofForImmutableModuleAccessInTaskCapableCrates") {
  const zc::StringPtr sources[] = {
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  let copy = cell;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  let reference = &cell;
  return value;
}
)zom"_zc,
  };
  for (const auto source : sources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 1);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 0);
    ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.AllowsSyncImmutableModuleAccessInTaskCapableCrates") {
  auto session = packageSession(R"zom(let shared: i32 = 7;
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  let copy = shared;
  let reference = &shared;
  return value;
}
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_REQUIRE(session->checkSources());
  ZC_EXPECT(!session->hasDiagnosticErrors());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 0);
  ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.AnchorsMutableTaskConflictsAtLaterIntroducer") {
  struct Case final {
    zc::StringPtr source;
    zc::StringPtr anchor;
  };
  const Case cases[] = {
      {R"zom(mut counter: i32 = 1;
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  return value;
}
)zom"_zc,
       "scope"_zc},
      {R"zom(fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  return value;
}
mut counter: i32 = 1;
)zom"_zc,
       "counter"_zc},
  };
  for (const auto& testCase : cases) {
    auto session = packageSession(testCase.source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 1);
    ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
    const auto expectedOffset = ZC_REQUIRE_NONNULL(testCase.source.find(testCase.anchor));
    bool found = false;
    for (const auto& diagnostic : finalizedDiagnostics(*session).authoritative().diagnostics()) {
      if (diagnostic.code() != diagnostics::DiagID::MutableGlobalAcrossTasks) continue;
      found = true;
      auto location = session->resolve(diagnostic.primary());
      const auto& resolved = ZC_REQUIRE_NONNULL(location);
      ZC_EXPECT(resolved.source == testCase.source.asBytes());
      ZC_EXPECT(resolved.range.byteStart == expectedOffset);
    }
    ZC_EXPECT(found);
  }
}

ZC_TEST("CompilerSessionTest.PreservesImmutableWriteAndMutBorrowRedLinesInTaskCrates") {
  const zc::StringPtr sources[] = {
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  cell = Cell { value: 2 };
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  let reference = &mut cell;
  return value;
}
)zom"_zc,
  };
  for (const auto source : sources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CannotMutateImmutableVariable) == 1);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 0);
    ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.RejectsProjectedMutableBorrowsOfImmutableModuleStorage") {
  const zc::StringPtr sources[] = {
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  let reference = &mut cell.value;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  let reference = &mut arr[0];
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  let reference = &mut arr[0].value;
  return value;
}
)zom"_zc,
  };
  for (const auto source : sources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CannotMutateImmutableVariable) == 1);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 0);
    ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.RejectsProjectedImmutableModuleWritesWithoutSyncDiagnostic") {
  const zc::StringPtr sources[] = {
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  cell.value = 2;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  cell.value += 1;
  return value;
}
)zom"_zc,
  };
  for (const auto source : sources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) ==
              1);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CannotMutateImmutableVariable) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 0);
    ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.RequiresSyncProofForProjectedSharedBorrowOfImmutableModuleLet") {
  const zc::StringPtr sources[] = {
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  let reference = &cell.value;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  let reference = &arr[0];
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  let reference = &arr[0].value;
  return value;
}
)zom"_zc,
  };
  for (const auto source : sources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 1);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CannotMutateImmutableVariable) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 0);
    ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.KeepsSyncProofForIndexReadsOfImmutableModuleLet") {
  const zc::StringPtr sources[] = {
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  mut local_arr: [i32; 2] = [0, 0];
  let reference = &mut local_arr[cell.value];
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  mut local_arr: [i32; 2] = [0, 0];
  local_arr[cell.value] = 1;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  mut local_arr: [i32; 2] = [0, 0];
  local_arr[0] = cell.value;
  return value;
}
)zom"_zc,
  };
  for (const auto source : sources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 1);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CannotMutateImmutableVariable) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 0);
    ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.KeepsConstantProjectionBorrowRedLine") {
  auto session = packageSession(R"zom(import core::marker::{Copy, Sync};
struct Pair { value: i32 }
unsafe impl Copy for Pair;
impl !Sync for Pair;
const pair: Pair = Pair { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  let reference = &pair.value;
  return value;
}
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ConstantAddressUnavailable) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 0);
  ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

ZC_TEST("CompilerSessionTest.RejectsImmutableModuleUpdateOperandsWithoutSyncDiagnostic") {
  const zc::StringPtr sources[] = {
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  cell.value++;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  cell.value--;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  ++cell.value;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  --cell.value;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  arr[0].value++;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  --arr[0].value;
  return value;
}
)zom"_zc,
  };
  for (const auto source : sources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) ==
              1);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CannotMutateImmutableVariable) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 0);
    ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.RejectsImmutableModuleDirectUpdatesWithoutSyncDiagnostic") {
  const zc::StringPtr sources[] = {
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  cell++;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  ++cell;
  return value;
}
)zom"_zc,
      R"zom(let counter: i32 = 1;
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  counter++;
  return value;
}
)zom"_zc,
      R"zom(let counter: i32 = 1;
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  ++counter;
  return value;
}
)zom"_zc,
  };
  for (const auto source : sources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) ==
              1);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CannotMutateImmutableVariable) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 0);
    ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.KeepsSyncProofForIndexOperandsOfUpdates") {
  const zc::StringPtr sources[] = {
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  mut local_arr: [i32; 2] = [0, 0];
  local_arr[cell.value]++;
  return value;
}
)zom"_zc,
      R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let cell: Cell = Cell { value: 1 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  mut local_arr: [i32; 2] = [0, 0];
  ++local_arr[cell.value];
  return value;
}
)zom"_zc,
  };
  for (const auto source : sources) {
    auto session = packageSession(source);
    ZC_REQUIRE(session->parseSources());
    ZC_REQUIRE(session->bindSources());
    ZC_EXPECT(!session->checkSources());
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 1);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) ==
              0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CannotMutateImmutableVariable) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 0);
    ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 0);
    ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
    ZC_EXPECT(session->getIncidents().empty());
  }
}

ZC_TEST("CompilerSessionTest.ExemptsUpdateBaseButKeepsSyncProofForIndexedFieldUpdate") {
  auto session = packageSession(R"zom(import core::marker::{Copy, Sync};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
impl !Sync for Cell;
let arr: [Cell; 2] = [Cell { value: 1 }, Cell { value: 2 }];
let other: Cell = Cell { value: 3 };
fn main() -> i32 {
  let value = scope { let x: i32 = 1; x };
  arr[other.value].value++;
  return value;
}
)zom"_zc);
  ZC_REQUIRE(session->parseSources());
  ZC_REQUIRE(session->bindSources());
  ZC_EXPECT(!session->checkSources());
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CrossTaskShareNotSync) == 1);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::FunctionBodySemanticsUnavailable) == 0);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::CannotMutateImmutableVariable) == 0);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::ModuleStorageTypeUnsupported) == 0);
  ZC_EXPECT(diagnosticCount(*session, diagnostics::DiagID::MutableGlobalAcrossTasks) == 0);
  ZC_EXPECT(session->getCheckerInvariantFailures().size() == 0);
  ZC_EXPECT(session->getIncidents().empty());
}

}  // namespace
}  // namespace zomlang::compiler::driver::session_test
