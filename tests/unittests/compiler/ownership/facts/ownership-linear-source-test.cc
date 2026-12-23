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

#include "compiler/ownership/facts/inputs.h"
#include "compiler/ownership/facts/linear-analysis.h"
#include "tests/unittests/compiler/mir/mir-pipeline-fixture.h"

namespace zomlang::compiler::ownership {
namespace {

using diagnostics::DiagID;
using facts::LinearSourceVerifier;

zc::String program(zc::StringPtr body) {
  return zc::str(
      "import core::marker::{Copy, Linear};\n"
      "struct Cell { value: i32 }\n"
      "impl !Copy for Cell;\n"
      "unsafe impl Linear for Cell;\n",
      body);
}

void rejected(zc::StringPtr source, DiagID primary = DiagID::LinearNotConsumed, size_t count = 1,
              size_t causes = 1) {
  mir::MirPipelineProbe probe(source);
  ZC_REQUIRE(probe.parsed() && probe.bound());
  ZC_REQUIRE(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.mirModuleCount() == 0);
  ZC_EXPECT(probe.sessionRef().getVerifiedExecutableMirModules().size() == 0);
  ZC_REQUIRE(probe.hasOnlyDiagnostic(primary));
  ZC_EXPECT(probe.diagnosticCount(primary) == count);
  const auto results = probe.diagnostics();
  const auto errors = ZC_REQUIRE_NONNULL(results).authoritative().diagnostics();
  const auto note = primary == DiagID::LinearConsumedTwice ? DiagID::LinearFirstConsumedHere
                                                           : DiagID::LinearInitializedHere;
  for (const auto& error : errors) {
    ZC_EXPECT(error.related().size() == causes);
    for (const auto& cause : error.related()) ZC_EXPECT(cause.code == note);
  }
}

ZC_TEST("Linear source verifier accepts a returned linear value") {
  const mir::MirPipelineFixture fixture(
      program("fn entry(input: Cell) -> Cell { return input; }"_zc));
  const auto& checked = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  const auto& inputs = checked.facts();
  ZC_EXPECT(LinearSourceVerifier::verify(checked.builtMir(), checked.eventOverlay(),
                                         inputs.resources(), inputs.flow())
                .isVerified());
  const auto& function = inputs.resources().functions()[0];
  ZC_REQUIRE(function.linearObligations.size() == 1);
  ZC_REQUIRE(function.linearObligations[0].consumptions.size() == 1);
  const auto& key = function.linearObligations[0].key;
  ZC_EXPECT(key.introduction.location.point.kind() == MirPointKind::Entry);
  const auto& use = function.linearObligations[0].consumptions[0];
  ZC_EXPECT(use.kind == facts::LinearConsumptionKind::Return);
  // A loan that blocks this return leaves the obligation pending at exit.
  // This exercises source verification before the session drops rejected MIR.
  const auto span = sourceForEvent(checked.builtMir().functions()[0], use.event);
  zc::Vector<SourceFailure> blocked;
  blocked.add(
      MoveOutOfBorrowFailure{function.owner,
                             use.event,
                             checked.builtMir().sourceFiles().expand(ZC_REQUIRE_NONNULL(span)),
                             {function.owner, use.place.place.clone()},
                             0,
                             {}});
  auto result = LinearSourceVerifier::verify(checked.builtMir(), checked.eventOverlay(),
                                             inputs.resources(), inputs.flow(), blocked.asPtr());
  ZC_REQUIRE(result.isSourceRejected());
  auto failures = zc::mv(result).takeSourceFailures();
  ZC_REQUIRE(failures.facts().size() == 1);
  ZC_REQUIRE(failures.facts()[0].is<LinearNotConsumedFailure>());
  const auto& failure = failures.facts()[0].get<LinearNotConsumedFailure>();
  ZC_EXPECT(failure.owner == function.owner);
  ZC_EXPECT(failure.primary.location.point.kind() == MirPointKind::Exit);
  ZC_EXPECT(failure.traversalOrdinal == 0);
  ZC_REQUIRE(failure.causes.size() == 1);
  ZC_EXPECT(failure.causes[0].event == key.introduction);
  ZC_EXPECT(failure.causes[0].span.byteStart() < failure.useSpan.byteStart());
}

ZC_TEST("Linear source verifier rejects foreign resources, event overlays and flow") {
  const auto source = program("fn entry(input: Cell) -> Cell { return input; }"_zc);
  const mir::MirPipelineFixture first(source);
  const mir::MirPipelineFixture second(source);
  const auto& local = first.sessionRef().getOwnershipCheckedMirModules()[0];
  const auto& other = second.sessionRef().getOwnershipCheckedMirModules()[0];
  const auto mismatch = [&](const auto& overlay, const auto& resources, const auto& flow) {
    auto result = LinearSourceVerifier::verify(local.builtMir(), overlay, resources, flow);
    ZC_REQUIRE(result.isIrInvariantRejected());
    auto failures = zc::mv(result).takeInvariantFailures();
    ZC_REQUIRE(failures.facts().size() == 1);
    ZC_EXPECT(failures.facts()[0].kind() == ir::IrFailureKind::InputRevisionMismatch);
  };
  mismatch(local.eventOverlay(), other.facts().resources(), local.facts().flow());
  mismatch(other.eventOverlay(), local.facts().resources(), local.facts().flow());
  mismatch(local.eventOverlay(), local.facts().resources(), other.facts().flow());
  ZC_EXPECT(facts::ResourceBuilder::build(local.facts().movePaths(), local.builtMir(),
                                          local.eventOverlay(), other.facts().flow())
                .isIrInvariantRejected());
}

ZC_TEST("Linear source verifier rejects an unconsumed linear value") {
  rejected(program("fn entry() -> i32 { let cell = Cell { value: 0 }; return cell.value; }"_zc));
  rejected(program("fn leak(x: Cell) -> i32 { return x.value; }"_zc));
  rejected(program("fn leak(x: Cell, c: bool) -> i32 { if (c) { return 1; } return 0; }"_zc),
           DiagID::LinearNotConsumed, 2);
}

ZC_TEST("Linear consumption on one arm does not discharge the other arm") {
  rejected(program(R"zom(
fn entry(x: Cell, c: bool, consume: fn(Cell) -> i32) -> i32 {
  if (c) { consume(x); }
  return 0;
}
)zom"_zc));
  rejected(program(R"zom(
fn entry(x: Cell, c: bool) -> Cell {
  if (c) { return Cell { value: 0 }; }
  return x;
}
)zom"_zc));
}

ZC_TEST("Linear storage death covers break, continue, and fallthrough") {
  rejected(program(R"zom(
fn entry(c: bool, stop: bool) -> i32 {
  while (c) {
    let x = Cell { value: 0 };
    if (stop) { break; }
    continue;
  }
  return 0;
}
)zom"_zc),
           DiagID::LinearNotConsumed, 2);
  rejected(program(R"zom(
fn entry(c: bool, make: fn() -> Cell) -> i32 {
  while (c) { let t = make(); }
  return 0;
}
)zom"_zc));
}

ZC_TEST(
    "Pending overwrites reject the displaced generation even when its replacement is returned") {
  rejected(program(R"zom(
fn entry(make: fn() -> Cell) -> Cell {
  mut x = make();
  x = make();
  return x;
}
)zom"_zc));
  rejected(program(R"zom(
fn entry(x: Cell, y: Cell) -> Cell {
  mut current = x;
  current = y;
  return current;
}
)zom"_zc));
}

ZC_TEST("Linear object parameters must consume every required field") {
  rejected(program(R"zom(
fn entry(input: { cell: Cell }) {}
)zom"_zc));
}

ZC_TEST("Linear object parameters can forward their fields by return") {
  const mir::MirPipelineFixture fixture(program(R"zom(
fn entry(input: { cell: Cell }) -> { cell: Cell } { return input; }
)zom"_zc));
  const auto& checked = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  const auto& inputs = checked.facts();
  ZC_EXPECT(LinearSourceVerifier::verify(checked.builtMir(), checked.eventOverlay(),
                                         inputs.resources(), inputs.flow())
                .isVerified());
  const auto& function = inputs.resources().functions()[0];
  ZC_REQUIRE(function.linearObligations.size() == 1);
  ZC_REQUIRE(function.linearObligations[0].consumptions.size() == 1);
  ZC_EXPECT(function.linearObligations[0].consumptions[0].kind ==
            facts::LinearConsumptionKind::Return);
}

ZC_TEST("Linear transfers do not count as first consumptions") {
  mir::MirPipelineProbe probe(program(R"zom(
fn entry(x: Cell) -> (Cell, Cell) {
  let saved = x;
  return (saved, x);
}
)zom"_zc));
  ZC_REQUIRE(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.hasOnlyDiagnostic(DiagID::UseAfterMove));
}

ZC_TEST("Rule 3 retains all reaching first consumptions and suppresses moved uses") {
  rejected(program(R"zom(
fn twice(x: Cell, c: bool, consume: fn(Cell) -> i32) -> i32 {
  if (c) { consume(x); } else { consume(x); }
  return consume(x);
}
)zom"_zc),
           DiagID::LinearConsumedTwice, 1, 2);
  rejected(program(R"zom(
fn twice(x: Cell, consume: fn(Cell, Cell) -> i32) -> i32 { return consume(x, x); }
)zom"_zc),
           DiagID::LinearConsumedTwice);
  rejected(program(R"zom(
struct Wrapper { item: Cell }
fn twice(x: Wrapper, consume: fn(Wrapper) -> i32) -> i32 {
  consume(x);
  return consume(x);
}
)zom"_zc),
           DiagID::LinearConsumedTwice);
}

ZC_TEST("The loop entry retains a pending exit and a first consumption on the backedge") {
  mir::MirPipelineProbe probe(program(R"zom(
fn entry(x: Cell, c: bool, consume: fn(Cell) -> i32) -> i32 {
  while (c) { consume(x); }
  return 0;
}
)zom"_zc));
  ZC_EXPECT(!probe.checked());
  ZC_EXPECT(probe.incidentCount() == 0);
  ZC_EXPECT(probe.diagnosticCount(DiagID::LinearNotConsumed) == 1);
  ZC_EXPECT(probe.diagnosticCount(DiagID::LinearConsumedTwice) == 1);
  ZC_EXPECT(probe.diagnosticCount(DiagID::UseAfterMove) == 0);
}

ZC_TEST("A rejected loop call preserves the first iteration's unconsumed result") {
  mir::MirPipelineProbe probe(program(R"zom(
fn take(x: Cell) -> Cell { return x; }
fn run(input: Cell, again: bool) -> Cell {
  while (true) {
    let result = take(input);
    if (again) { continue; }
    return result;
  }
}
)zom"_zc));
  ZC_REQUIRE(!probe.checked() && probe.incidentCount() == 0);
  ZC_EXPECT(probe.diagnosticCount(DiagID::LinearNotConsumed) == 1);
  ZC_EXPECT(probe.diagnosticCount(DiagID::LinearConsumedTwice) == 1);
  ZC_EXPECT(probe.diagnosticCount(DiagID::UseAfterMove) == 0);
}

ZC_TEST("Pending crosses an unchanged backedge or a cycle of nested local transfers") {
  const mir::MirPipelineFixture fixture(program(R"zom(
fn entry(x: Cell, c: bool, moveIt: bool) -> Cell {
  mut current = x;
  while (c) {
    if (moveIt) {
      let temporary = current;
      current = temporary;
    }
  }
  return current;
}
)zom"_zc));
  const auto& session = fixture.sessionRef();
  const auto& checked = session.getOwnershipCheckedMirModules()[0];
  const auto& function = checked.facts().resources().functions()[0];
  ZC_REQUIRE(function.facts.size() == 1);
  ZC_REQUIRE(function.linearObligations.size() == 1);
  ZC_REQUIRE(function.linearCarriers.size() == 4);
  bool foundCycle = false;
  bool foundJoin = false;
  for (const auto& scc : function.linearSccs) foundCycle |= scc.carriers.size() == 2;
  for (const auto& carrier : function.linearCarriers) foundJoin |= carrier.incoming.size() == 2;
  ZC_EXPECT(foundCycle && foundJoin);
  const auto records = session.getVerifiedExecutableMirModules()[0].discharges();
  ZC_REQUIRE(records.size() == 1);
  ZC_EXPECT(records[0].place.place.local() != function.facts[0].subject.origin.place.local());
  const auto& overlay = checked.eventOverlay().functions()[0];
  const auto& body = checked.builtMir().functions()[0];
  const auto& flow = checked.facts().flow();
  facts::ResourceFunction candidate;
  candidate.owner = function.owner;
  ZC_REQUIRE(facts::detail::buildLinear(candidate, body, overlay, flow));
  ZC_REQUIRE(facts::detail::verifyLinearInventory(candidate, body, overlay, flow));
  candidate.linearSccs.removeLast();
  ZC_EXPECT(!facts::detail::verifyLinearInventory(candidate, body, overlay, flow));
}

ZC_TEST("A verified Copy creates a distinct linear destination obligation") {
  rejected(R"zom(
import core::marker::{Linear};
struct Cell { value: i32 }
unsafe impl Linear for Cell;
fn entry(x: Cell) -> Cell { let y = x; return y; }
)zom"_zc);
  rejected(R"zom(
import core::marker::{Copy, Linear};
struct Cell { value: i32 }
unsafe impl Copy for Cell;
unsafe impl Linear for Cell;
fn entry(x: Cell) -> Cell { let y = x; return x; }
)zom"_zc);
}

ZC_TEST("Only the toolchain marker creates a linear obligation") {
  const mir::MirPipelineFixture fixture(R"zom(
interface Linear {}
struct Cell { value: i32 }
unsafe impl Linear for Cell;
fn entry(x: Cell) -> i32 { let y = x; return y.value; }
)zom"_zc);
  const auto& checked = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  ZC_EXPECT(checked.facts().resources().functions()[0].linearObligations.empty());
  rejected(R"zom(
import core::marker::{Linear};
struct Cell { value: i32; deinit() {} }
unsafe impl Linear for Cell;
fn leak(x: Cell) -> i32 { return x.value; }
)zom"_zc);
}

ZC_TEST("Component obligations follow aggregate moves and independent tuple fields") {
  rejected(program(R"zom(
struct Wrapper { item: Cell, count: i32 }
fn leak(x: Wrapper) -> i32 { let y = x; return y.count; }
)zom"_zc));
  rejected(program("fn leak(x: (Cell, Cell)) -> Cell { return x.0; }"_zc));
  const mir::MirPipelineFixture fixture(program(R"zom(
fn entry(x: (Cell, Cell), consume: fn(Cell) -> i32) -> i32 {
  let a = x.0;
  consume(a);
  return consume(x.1);
}
)zom"_zc));
  const auto& checked = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  const auto& function = checked.facts().resources().functions()[0];
  ZC_REQUIRE(function.linearObligations.size() == 2);
  for (const auto& obligation : function.linearObligations) {
    ZC_REQUIRE(obligation.consumptions.size() == 1);
    ZC_EXPECT(obligation.consumptions[0].kind == facts::LinearConsumptionKind::ConsumingCall);
  }
}

ZC_TEST("Rejected input operands do not generate linear call results") {
  mir::MirPipelineProbe moved(program(R"zom(
fn take(x: Cell) -> Cell { return x; }
fn entry(x: Cell) -> Cell {
  let saved = x;
  take(x);
  return saved;
}
)zom"_zc));
  ZC_REQUIRE(!moved.checked() && moved.incidentCount() == 0);
  ZC_EXPECT(moved.hasOnlyDiagnostic(DiagID::UseAfterMove));
  mir::MirPipelineProbe partial(program(R"zom(
struct Pair { first: Cell, second: Cell }
fn take(x: Pair) -> Pair { return x; }
fn run(input: Pair) -> Cell {
  let saved = input.first;
  take(input);
  return saved;
}
)zom"_zc));
  ZC_REQUIRE(!partial.checked() && partial.incidentCount() == 0);
  ZC_EXPECT(partial.hasOnlyDiagnostic(DiagID::UseAfterMove));
  mir::MirPipelineProbe blocked(program(R"zom(
fn take(x: Cell) -> Cell { return x; }
fn entry(x: Cell) -> Cell {
  let loan = &x;
  take(x);
  let observe = loan.value;
  return x;
}
)zom"_zc));
  ZC_REQUIRE(!blocked.checked() && blocked.incidentCount() == 0);
  ZC_EXPECT(blocked.hasOnlyDiagnostic(DiagID::MoveOutOfBorrow));
}

ZC_TEST("A blocked move retains the pending source until its lifetime exit") {
  mir::MirPipelineProbe probe(program(R"zom(
fn entry(x: Cell, consume: fn(Cell) -> i32) -> i32 {
  let loan = &x;
  let result = consume(x);
  return result + loan.value;
}
)zom"_zc));
  ZC_REQUIRE(!probe.checked() && probe.incidentCount() == 0);
  ZC_EXPECT(probe.diagnosticCount(DiagID::MoveOutOfBorrow) == 1);
  ZC_EXPECT(probe.diagnosticCount(DiagID::LinearNotConsumed) == 1);
}

ZC_TEST("Reentering a static introduction rejects only the pending alternative") {
  rejected(program(R"zom(
fn entry(repeat: bool) -> Cell {
  mut current: Cell;
  while (true) {
    current = Cell { value: 0 };
    if (repeat) { continue; }
    return current;
  }
}
)zom"_zc));
  const mir::MirPipelineFixture forever(program(R"zom(
fn entry(input: Cell) -> i32 { while (true) { continue; } }
)zom"_zc));
  const auto& session = forever.sessionRef();
  ZC_REQUIRE(session.getVerifiedExecutableMirModules().size() == 1);
  ZC_EXPECT(session.getVerifiedExecutableMirModules()[0].discharges().size() == 0);
}

ZC_TEST("A maximal linear owner retains its moved fields through its own transfer") {
  const mir::MirPipelineFixture fixture(program(R"zom(
struct Wrapper { item: Cell }
unsafe impl Linear for Wrapper;
fn entry(input: Cell) -> Wrapper {
  let wrapper = Wrapper { item: input };
  let saved = wrapper;
  return saved;
}
)zom"_zc));
  const auto& checked = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  const auto& resources = checked.facts().resources().functions()[0];
  ZC_EXPECT(resources.castRoutes.empty());
  for (const auto& obligation : resources.linearObligations) {
    ZC_EXPECT(obligation.consumptions.size() == 1);
  }
}

ZC_TEST("Fixed arrays require each component at exit and support owned iteration") {
  rejected(program("fn entry(input: [Cell; 2]) -> i32 { return 0; }"_zc), DiagID::LinearNotConsumed,
           2);
  const mir::MirPipelineFixture fixture(program(R"zom(
fn entry(x: [Cell; 2], consume: fn(Cell) -> i32) -> i32 {
  for item in x { consume(item); }
  return 0;
}
)zom"_zc));
  const auto& checked = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  const auto& resources = checked.facts().resources().functions()[0];
  ZC_REQUIRE(resources.linearObligations.size() == 2);
  for (const auto& obligation : resources.linearObligations) {
    ZC_EXPECT(obligation.consumptions.size() == 1);
  }
}

ZC_TEST("Constant array slots preserve distinct copy obligations") {
  const mir::MirPipelineFixture fixture(R"zom(
import core::marker::{Linear};
struct Cell { value: i32 }
unsafe impl Linear for Cell;
fn entry(a: Cell, b: Cell, consume: fn(Cell) -> i32) -> i32 {
  let x: [Cell; 2] = [a, b];
  consume(x[0]);
  consume(x[1]);
  consume(a);
  return consume(b);
}
)zom"_zc);
  const auto& checked = fixture.sessionRef().getOwnershipCheckedMirModules()[0];
  const auto& resources = checked.facts().resources().functions()[0];
  ZC_EXPECT(resources.linearObligations.size() == 4);
}

}  // namespace
}  // namespace zomlang::compiler::ownership
