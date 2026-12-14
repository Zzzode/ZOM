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
// See the License for the specific language governing permissions and
// limitations under the License.

#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::checker::body {
namespace {

using diagnostics::DiagID;
using mir::MirPipelineProbe;

/// \brief Runs one source through parse -> bind -> check and asserts the
/// expected diagnostic code is emitted at least once.
void expectDiagnostic(zc::StringPtr source, DiagID code) {
  MirPipelineProbe probe(source);
  ZC_EXPECT(probe.diagnosticCount(code) >= 1);
}

}  // namespace

ZC_TEST("GenericMethodCall.ImplicitAndExplicitCallsCheckClean") {
  MirPipelineProbe probe(
      "interface I { fn id<T>(this, x: T) -> T; }\n"
      "struct S { value: i32 }\n"
      "impl I for S { fn id<T>(this, x: T) -> T { return x; } }\n"
      "fn entry() -> i32 {\n"
      "  let s = S { value: 1 };\n"
      "  let explicit = s.id<i32>(40);\n"
      "  let inferred = s.id(2);\n"
      "  return explicit + inferred;\n"
      "}\n");
  ZC_EXPECT(probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
}

ZC_TEST("GenericMethodCall.MutatingReceiverOnImmutableLetReportsZOM4024") {
  expectDiagnostic(
      "interface I { mutating fn set<T>(this, x: T) -> i32; }\n"
      "struct S { value: i32 }\n"
      "impl I for S { mutating fn set<T>(this, x: T) -> i32 { return this.value; } }\n"
      "fn entry() -> i32 { let s = S { value: 1 }; return s.set<i32>(2); }\n",
      DiagID::CannotMutateImmutableVariable);
}

ZC_TEST("GenericMethodCall.UnsatisfiedBoundReportsZOM4018") {
  expectDiagnostic(
      "interface B {}\n"
      "interface I { fn m<T: B>(this, x: T) -> T; }\n"
      "struct S {}\n"
      "impl I for S { fn m<T: B>(this, x: T) -> T { return x; } }\n"
      "fn entry() -> i32 { let s = S {}; return s.m<i32>(3); }\n",
      DiagID::CheckerTraitNotImplemented);
}

ZC_TEST("GenericMethodCall.ExplicitTypeArgumentCountMismatchReportsZOM4016") {
  expectDiagnostic(
      "interface I { fn id<T>(this, x: T) -> T; }\n"
      "struct S { value: i32 }\n"
      "impl I for S { fn id<T>(this, x: T) -> T { return x; } }\n"
      "fn entry() -> i32 { let s = S { value: 1 }; return s.id<i32, i64>(1); }\n",
      DiagID::ExplicitTypeArgumentCountMismatch);
}

ZC_TEST("GenericMethodCall.ArgumentCountMismatchReportsZOM4036") {
  expectDiagnostic(
      "interface I { fn id<T>(this, x: T) -> T; }\n"
      "struct S { value: i32 }\n"
      "impl I for S { fn id<T>(this, x: T) -> T { return x; } }\n"
      "fn entry() -> i32 { let s = S { value: 1 }; return s.id<i32>(1, 2); }\n",
      DiagID::CallArgumentCountMismatch);
}

ZC_TEST("GenericMethodCall.CannotInferTypeParameterReportsZOM4014") {
  expectDiagnostic(
      "interface I { fn make<T>(this) -> T; }\n"
      "struct S {}\n"
      "impl I for S { fn make<T>(this) -> T { } }\n"
      "fn entry() -> i32 { let s = S {}; return s.make(); }\n",
      DiagID::CannotInferTypeParameter);
}

ZC_TEST("GenericMethodCall.ConflictingInferenceReportsZOM4010") {
  expectDiagnostic(
      "interface I { fn pair<T>(this, a: T, b: T) -> T; }\n"
      "struct S {}\n"
      "impl I for S { fn pair<T>(this, a: T, b: T) -> T { return a; } }\n"
      "fn entry() -> i32 {\n"
      "  let s = S {}; let a: i32 = 1; let b: i64 = 2;\n"
      "  return s.pair(a, b);\n"
      "}\n",
      DiagID::CannotUnifyTypes);
}

ZC_TEST("GenericMethodCall.NonScalarCarrierReportsZOM4099") {
  expectDiagnostic(
      "interface I { fn id<T>(this, x: T) -> T; }\n"
      "struct S { value: i32 }\n"
      "impl I for S { fn id<T>(this, x: T) -> T { return x; } }\n"
      "fn entry() -> u8 { let s = S { value: 1 }; let x: u8 = 1; "
      "return s.id<u8>(x); }\n",
      DiagID::FunctionBodySemanticsUnavailable);
}

// Regression for the objectSafetyCauses canonical-order ICE: an interface with
// several generic methods must publish regardless of source/digest order.
ZC_TEST("GenericMethodCall.MultipleGenericMethodsDoNotIce") {
  MirPipelineProbe probe(
      "interface Echo {\n"
      "  fn identity<T>(this, x: T) -> T;\n"
      "  fn taggedCount<T>(this, marker: T) -> i32;\n"
      "  fn count(this) -> i32;\n"
      "}\n"
      "struct Dog { count: i32 }\n"
      "impl Echo for Dog {\n"
      "  fn identity<T>(this, x: T) -> T { return x; }\n"
      "  fn taggedCount<T>(this, marker: T) -> i32 { return this.count; }\n"
      "  fn count(this) -> i32 { return this.count; }\n"
      "}\n"
      "fn entry() -> i32 {\n"
      "  let dog = Dog { count: 7 };\n"
      "  let a = dog.identity<i32>(20);\n"
      "  let b = dog.identity(8);\n"
      "  let c = dog.taggedCount<i32>(0);\n"
      "  let d = dog.count();\n"
      "  return a + b + c + d;\n"
      "}\n");
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.checked());
  ZC_EXPECT(probe.diagnosticCount(DiagID::FunctionBodySemanticsUnavailable) == 0);
}

// An inherent generic method on the nominal wins over a same-named trait impl.
ZC_TEST("GenericMethodCall.InherentMethodTakesPrecedenceOverTraitImpl") {
  MirPipelineProbe probe(
      "interface I { fn m<T>(this, x: T) -> T; }\n"
      "struct S { value: i32\n"
      "  fn m<T>(this, x: T) -> T { return x; }\n"
      "}\n"
      "impl I for S { fn m<T>(this, x: T) -> T { return x; } }\n"
      "fn entry() -> i32 { let s = S { value: 1 }; return s.m<i32>(5); }\n");
  ZC_EXPECT(probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
}

}  // namespace zomlang::compiler::checker::body
