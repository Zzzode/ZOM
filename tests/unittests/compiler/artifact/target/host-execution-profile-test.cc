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

// RFC 0043 O5/KR5.4 slice: prove the host-execution compatibility comparison is
// a pure, total decision over the five RFC 0043 host dimensions (operating
// system, CPU architecture, object format, pointer width, and required ABI
// capabilities). `zomc run` applies the decision before spawning the executable.

#include "compiler/artifact/target/host-execution-profile.h"

#include "compiler/target/target-registry.h"
#include "zc/core/vector.h"
#include "zc/ztest/test.h"

namespace zomlang::compiler::artifact {
namespace {

zc::Array<zc::String> noCapabilities() { return zc::Array<zc::String>(); }

zc::Array<zc::String> oneCapability(zc::StringPtr a) {
  zc::Vector<zc::String> result(1);
  result.add(zc::str(a));
  return result.releaseAsArray();
}

zc::Array<zc::String> twoCapabilities(zc::StringPtr a, zc::StringPtr b) {
  zc::Vector<zc::String> result(2);
  result.add(zc::str(a));
  result.add(zc::str(b));
  return result.releaseAsArray();
}

HostExecutionProfile profile(zc::StringPtr os, zc::StringPtr arch, target::ObjectFormat format,
                             uint32_t pointerWidth, zc::Array<zc::String>&& caps) {
  auto value = HostExecutionProfile::make(os, arch, format, pointerWidth, zc::mv(caps));
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(zc::mv(value));
}

// The canonical host: linux / x86_64 / ELF / 64-bit with two ABI capabilities.
HostExecutionProfile linuxHost() {
  return profile("linux"_zc, "x86_64"_zc, target::ObjectFormat::Elf, 64,
                 twoCapabilities("sse2"_zc, "sysv"_zc));
}

// An artifact identical to the host is executable.
ZC_TEST("Host compatibility accepts an identical artifact") {
  auto result = runCompatibility(linuxHost(), linuxHost());
  ZC_EXPECT(result.isCompatible());
}

// An artifact requiring a subset of the host's ABI capabilities is executable.
ZC_TEST("Host compatibility accepts an ABI capability subset") {
  auto artifact =
      profile("linux"_zc, "x86_64"_zc, target::ObjectFormat::Elf, 64, oneCapability("sysv"_zc));
  auto result = runCompatibility(artifact, linuxHost());
  ZC_EXPECT(result.isCompatible());

  auto empty = profile("linux"_zc, "x86_64"_zc, target::ObjectFormat::Elf, 64, noCapabilities());
  ZC_EXPECT(runCompatibility(empty, linuxHost()).isCompatible());
}

// A differing operating system is an OperatingSystem mismatch.
ZC_TEST("Host compatibility rejects an operating-system mismatch") {
  auto artifact = profile("darwin"_zc, "x86_64"_zc, target::ObjectFormat::Elf, 64,
                          twoCapabilities("sse2"_zc, "sysv"_zc));
  auto result = runCompatibility(artifact, linuxHost());
  ZC_REQUIRE(!result.isCompatible());
  ZC_EXPECT(result.reason() == HostMismatchReason::OperatingSystem);
}

// A differing CPU architecture is a CpuArchitecture mismatch.
ZC_TEST("Host compatibility rejects a cpu-architecture mismatch") {
  auto artifact = profile("linux"_zc, "aarch64"_zc, target::ObjectFormat::Elf, 64,
                          twoCapabilities("sse2"_zc, "sysv"_zc));
  auto result = runCompatibility(artifact, linuxHost());
  ZC_REQUIRE(!result.isCompatible());
  ZC_EXPECT(result.reason() == HostMismatchReason::CpuArchitecture);
}

// A differing object format is an ObjectFormatKind mismatch.
ZC_TEST("Host compatibility rejects an object-format mismatch") {
  auto artifact = profile("linux"_zc, "x86_64"_zc, target::ObjectFormat::MachO, 64,
                          twoCapabilities("sse2"_zc, "sysv"_zc));
  auto result = runCompatibility(artifact, linuxHost());
  ZC_REQUIRE(!result.isCompatible());
  ZC_EXPECT(result.reason() == HostMismatchReason::ObjectFormatKind);
}

// A differing pointer width is a PointerWidth mismatch.
ZC_TEST("Host compatibility rejects a pointer-width mismatch") {
  auto artifact = profile("linux"_zc, "x86_64"_zc, target::ObjectFormat::Elf, 32,
                          twoCapabilities("sse2"_zc, "sysv"_zc));
  auto result = runCompatibility(artifact, linuxHost());
  ZC_REQUIRE(!result.isCompatible());
  ZC_EXPECT(result.reason() == HostMismatchReason::PointerWidth);
}

// An ABI capability the host does not provide is an AbiCapability mismatch.
ZC_TEST("Host compatibility rejects a missing ABI capability") {
  auto artifact = profile("linux"_zc, "x86_64"_zc, target::ObjectFormat::Elf, 64,
                          twoCapabilities("avx512"_zc, "sysv"_zc));
  auto result = runCompatibility(artifact, linuxHost());
  ZC_REQUIRE(!result.isCompatible());
  ZC_EXPECT(result.reason() == HostMismatchReason::AbiCapability);
}

// The factory rejects an empty operating system or architecture, a zero pointer
// width, and a non-ascending ABI capability set.
ZC_TEST("Host execution profile factory rejects malformed input") {
  ZC_EXPECT(HostExecutionProfile::make(""_zc, "x86_64"_zc, target::ObjectFormat::Elf, 64,
                                       noCapabilities()) == zc::none);
  ZC_EXPECT(HostExecutionProfile::make("linux"_zc, ""_zc, target::ObjectFormat::Elf, 64,
                                       noCapabilities()) == zc::none);
  ZC_EXPECT(HostExecutionProfile::make("linux"_zc, "x86_64"_zc, target::ObjectFormat::Elf, 0,
                                       noCapabilities()) == zc::none);
  ZC_EXPECT(HostExecutionProfile::make("linux"_zc, "x86_64"_zc, target::ObjectFormat::Elf, 64,
                                       twoCapabilities("sysv"_zc, "sse2"_zc)) == zc::none);
  ZC_EXPECT(HostExecutionProfile::make("linux"_zc, "x86_64"_zc, target::ObjectFormat::Elf, 64,
                                       twoCapabilities("sysv"_zc, "sysv"_zc)) == zc::none);
}

ZC_TEST("Current host profile describes the test process") {
  auto host = currentHostExecutionProfile();
#if (defined(__linux__) || defined(__APPLE__)) && \
    (defined(__x86_64__) || defined(__aarch64__) || defined(__arm64__))
  const auto& current = ZC_REQUIRE_NONNULL(host);
#if defined(__linux__)
  ZC_EXPECT(current.operatingSystem() == "linux"_zc);
  ZC_EXPECT(current.objectFormat() == target::ObjectFormat::Elf);
#else
  ZC_EXPECT(current.operatingSystem() == "darwin"_zc);
  ZC_EXPECT(current.objectFormat() == target::ObjectFormat::MachO);
#endif
#if defined(__x86_64__)
  ZC_EXPECT(current.cpuArchitecture() == "x86_64"_zc);
#else
  ZC_EXPECT(current.cpuArchitecture() == "aarch64"_zc);
#endif
  ZC_EXPECT(current.pointerWidthBits() == sizeof(void*) * 8);
#else
  ZC_EXPECT(host == zc::none);
#endif
}

// The artifact profile uses the inspected object and the declared target triple.
ExecutableInspectionProfile inspectionOf(target::ObjectFormat format, ExecutableMachine machine,
                                         uint32_t pointerWidth) {
  auto interpreter =
      format == target::ObjectFormat::Elf ? zc::heapString("/lib/ld.so") : zc::String();
  auto value =
      ExecutableInspectionProfile::make(format, machine, pointerWidth, zc::Array<zc::String>(),
                                        zc::str("__zom_"), zc::mv(interpreter));
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(zc::mv(value));
}

ZC_TEST("Artifact profile from an aarch64 triple mismatches an x86-64 host") {
  auto artifact = artifactExecutionProfileFromInspection(
      "aarch64-unknown-linux-gnu"_zc,
      inspectionOf(target::ObjectFormat::Elf, ExecutableMachine::AArch64, 64));
  ZC_REQUIRE(artifact != zc::none);
  auto result = runCompatibility(ZC_REQUIRE_NONNULL(zc::mv(artifact)), linuxHost());
  ZC_REQUIRE(!result.isCompatible());
  ZC_EXPECT(result.reason() == HostMismatchReason::CpuArchitecture);
}

ZC_TEST("Artifact profile from an x86-64 triple matches the x86-64 host") {
  auto artifact = artifactExecutionProfileFromInspection(
      "x86_64-unknown-linux-gnu"_zc,
      inspectionOf(target::ObjectFormat::Elf, ExecutableMachine::X86_64, 64));
  ZC_REQUIRE(artifact != zc::none);
  ZC_EXPECT(runCompatibility(ZC_REQUIRE_NONNULL(zc::mv(artifact)), linuxHost()).isCompatible());
}

// The artifact profile factory fails closed on a malformed triple, an
// unsupported operating system or architecture, and a triple architecture that
// disagrees with the inspection machine.
ZC_TEST("Artifact profile from inspection fails closed on malformed or inconsistent input") {
  const auto x86 = target::ObjectFormat::Elf;
  // Fewer than three fields (arch-vendor-os) is malformed.
  ZC_EXPECT(artifactExecutionProfileFromInspection(
                "x86_64-unknown"_zc, inspectionOf(x86, ExecutableMachine::X86_64, 64)) == zc::none);
  // An empty field is malformed.
  ZC_EXPECT(artifactExecutionProfileFromInspection(
                "x86_64--linux-gnu"_zc, inspectionOf(x86, ExecutableMachine::X86_64, 64)) ==
            zc::none);
  // An unsupported architecture is rejected.
  ZC_EXPECT(artifactExecutionProfileFromInspection(
                "riscv64-unknown-linux-gnu"_zc, inspectionOf(x86, ExecutableMachine::X86_64, 64)) ==
            zc::none);
  // An unsupported operating system is rejected.
  ZC_EXPECT(artifactExecutionProfileFromInspection(
                "x86_64-unknown-freebsd"_zc, inspectionOf(x86, ExecutableMachine::X86_64, 64)) ==
            zc::none);
  // A triple architecture that disagrees with the inspection machine is rejected
  // (x86_64 triple but the machine says AArch64, and vice versa).
  ZC_EXPECT(artifactExecutionProfileFromInspection(
                "x86_64-unknown-linux-gnu"_zc, inspectionOf(x86, ExecutableMachine::AArch64, 64)) ==
            zc::none);
  ZC_EXPECT(artifactExecutionProfileFromInspection(
                "aarch64-unknown-linux-gnu"_zc, inspectionOf(x86, ExecutableMachine::X86_64, 64)) ==
            zc::none);
}

// The spec-based factory builds the profile from the intended target before
// any artifact exists.
target::CanonicalTargetSpec targetSpec(zc::StringPtr triple, target::ObjectFormat format) {
  zc::Vector<target::CanonicalTargetFeature> features;
  auto value =
      target::CanonicalTargetSpec::from(triple, "e-m:e-i64:64"_zc, "generic"_zc, zc::mv(features),
                                        "zom"_zc, target::BackendPanicStrategy::Abort, format);
  ZC_REQUIRE(value != zc::none);
  return ZC_REQUIRE_NONNULL(zc::mv(value));
}

ZC_TEST("Artifact profile from an aarch64 target spec mismatches an x86-64 host") {
  auto artifact = artifactExecutionProfileFromTargetSpec(
      targetSpec("aarch64-unknown-linux-gnu"_zc, target::ObjectFormat::Elf));
  ZC_REQUIRE(artifact != zc::none);
  auto result = runCompatibility(ZC_REQUIRE_NONNULL(zc::mv(artifact)), linuxHost());
  ZC_REQUIRE(!result.isCompatible());
  ZC_EXPECT(result.reason() == HostMismatchReason::CpuArchitecture);
}

ZC_TEST("Artifact profile from an x86-64 target spec matches the x86-64 host") {
  auto artifact = artifactExecutionProfileFromTargetSpec(
      targetSpec("x86_64-unknown-linux-gnu"_zc, target::ObjectFormat::Elf));
  ZC_REQUIRE(artifact != zc::none);
  ZC_EXPECT(runCompatibility(ZC_REQUIRE_NONNULL(zc::mv(artifact)), linuxHost()).isCompatible());
}

ZC_TEST("Artifact profile from a MachO target spec mismatches the host object format") {
  auto artifact = artifactExecutionProfileFromTargetSpec(
      targetSpec("x86_64-unknown-linux-gnu"_zc, target::ObjectFormat::MachO));
  ZC_REQUIRE(artifact != zc::none);
  auto result = runCompatibility(ZC_REQUIRE_NONNULL(zc::mv(artifact)), linuxHost());
  ZC_REQUIRE(!result.isCompatible());
  ZC_EXPECT(result.reason() == HostMismatchReason::ObjectFormatKind);
}

// The spec-based factory fails closed on a malformed triple, an unsupported
// architecture, and an unsupported operating system.
ZC_TEST("Artifact profile from target spec fails closed on malformed or unsupported input") {
  // Fewer than three fields (arch-vendor-os) is malformed.
  ZC_EXPECT(artifactExecutionProfileFromTargetSpec(
                targetSpec("x86_64-unknown"_zc, target::ObjectFormat::Elf)) == zc::none);
  // An empty field is malformed.
  ZC_EXPECT(artifactExecutionProfileFromTargetSpec(
                targetSpec("x86_64--linux-gnu"_zc, target::ObjectFormat::Elf)) == zc::none);
  // An unsupported architecture is rejected.
  ZC_EXPECT(artifactExecutionProfileFromTargetSpec(
                targetSpec("riscv64-unknown-linux-gnu"_zc, target::ObjectFormat::Elf)) == zc::none);
  // An unsupported operating system is rejected.
  ZC_EXPECT(artifactExecutionProfileFromTargetSpec(
                targetSpec("x86_64-unknown-freebsd"_zc, target::ObjectFormat::Elf)) == zc::none);
}

}  // namespace
}  // namespace zomlang::compiler::artifact
