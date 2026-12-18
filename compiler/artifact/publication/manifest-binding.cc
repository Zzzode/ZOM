// Copyright (c) 2026 Zode.Z. All rights reserved.
//
// Licensed under the Apache License, Version 2.0.

#include "compiler/artifact/publication/executable-publication.h"
#include "compiler/basic/crypto/sha256.h"
#include "zc/core/debug.h"

namespace zomlang::compiler::artifact {
namespace {

void appendUint64(zc::Vector<uint8_t>& out, uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8) {
    out.add(static_cast<uint8_t>(value >> static_cast<uint32_t>(shift)));
  }
}

void appendFrame(zc::Vector<uint8_t>& out, zc::ArrayPtr<const uint8_t> value) {
  appendUint64(out, value.size());
  out.addAll(value);
}

void appendFrame(zc::Vector<uint8_t>& out, zc::StringPtr value) {
  appendUint64(out, value.size());
  for (char byte : value) { out.add(static_cast<uint8_t>(byte)); }
}

void appendInputRecord(zc::Vector<uint8_t>& out, const LinkInputRecord& record) {
  appendFrame(out, record.path());
  out.add(static_cast<uint8_t>(record.role()));
  appendFrame(out, record.digest().bytes());
  appendUint64(out, record.byteCount());
}

void appendInputSequence(zc::Vector<uint8_t>& out, zc::ArrayPtr<const LinkInputRecord> records) {
  appendUint64(out, records.size());
  for (const LinkInputRecord& record : records) { appendInputRecord(out, record); }
}

identity::Sha256Digest requireDigest(zc::ArrayPtr<const uint8_t> bytes) {
  auto digest = identity::sha256(bytes);
  ZC_IF_SOME(value, digest) { return value; }
  ZC_UNREACHABLE
}

}  // namespace

zc::Array<identity::Sha256Digest> ExecutablePublicationManifestBinding::inputArtifactDigests(
    const VerifiedLinkPlan& plan) {
  zc::Vector<identity::Sha256Digest> values;
  auto add = [&](zc::ArrayPtr<const LinkInputRecord> records) {
    for (const LinkInputRecord& record : records) { values.add(record.digest()); }
  };
  add(plan.toolchainClosure().crtObjects());
  add(plan.objectRecords());
  add(plan.runtimeRecords());
  add(plan.toolchainClosure().defaultLibraries());
  add(plan.toolchainClosure().linkerSupport());
  add(plan.toolchainClosure().dynamicLinker());
  return values.releaseAsArray();
}

identity::Sha256Digest ExecutablePublicationManifestBinding::toolchainIdentity(
    const VerifiedLinkPlan& plan) {
  const ToolchainClosureRecord& closure = plan.toolchainClosure();
  zc::Vector<uint8_t> bytes;
  for (char byte : "zom.toolchain-closure"_zc) { bytes.add(static_cast<uint8_t>(byte)); }
  bytes.add(0);
  appendFrame(bytes, closure.targetSpecificationIdentity());
  appendFrame(bytes, closure.sysroot());
  bytes.add(static_cast<uint8_t>(closure.linkerKind()));
  appendFrame(bytes, closure.linkerPath());
  appendFrame(bytes, closure.linkerDigest().bytes());
  appendUint64(bytes, closure.linkerByteCount());
  appendInputSequence(bytes, closure.crtObjects());
  appendInputSequence(bytes, closure.defaultLibraries());
  appendInputSequence(bytes, closure.linkerSupport());
  appendInputSequence(bytes, closure.dynamicLinker());
  return requireDigest(bytes.asPtr());
}

}  // namespace zomlang::compiler::artifact
