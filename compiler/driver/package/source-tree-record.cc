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

#include "compiler/driver/package/source-tree.h"
#include "compiler/identity/canonical/canonical-encoder.h"

namespace zomlang::compiler::driver::package {
namespace {

zc::Array<uint8_t> encodePath(const identity::CanonicalRelativePath& path) {
  identity::CanonicalEncoder encoder;
  path.encode(encoder);
  return encoder.finish();
}

bool encodedLess(const SourceTreeFile& left, const SourceTreeFile& right) {
  return encodePath(left.path()).asPtr() < encodePath(right.path()).asPtr();
}

zc::Maybe<identity::Sha256Digest> computeTreeDigest(zc::ArrayPtr<const SourceTreeFile> files) {
  identity::CanonicalEncoder encoder;
  encoder.encodeSequenceSize(files.size());
  for (const auto& file : files) { file.encode(encoder); }
  auto encoded = encoder.finish();

  identity::Sha256Hasher hasher;
  const uint8_t separator = 0;
  if (!hasher.update("zom.source-tree"_zc.asBytes()) ||
      !hasher.update(zc::arrayPtr(&separator, 1)) || !hasher.update(encoded.asPtr())) {
    return zc::none;
  }
  return hasher.finish();
}

}  // namespace

SourceTreeFile::SourceTreeFile(identity::CanonicalRelativePath&& path, uint64_t byteLength,
                               const identity::Sha256Digest& contentDigest) noexcept
    : pathValue(zc::mv(path)), byteLengthValue(byteLength), contentDigestValue(contentDigest) {}

SourceTreeFile SourceTreeFile::from(identity::CanonicalRelativePath&& path, uint64_t byteLength,
                                    const identity::Sha256Digest& contentDigest) {
  return SourceTreeFile(zc::mv(path), byteLength, contentDigest);
}

SourceTreeFile SourceTreeFile::clone() const {
  return SourceTreeFile(pathValue.clone(), byteLengthValue, contentDigestValue);
}

const identity::CanonicalRelativePath& SourceTreeFile::path() const noexcept { return pathValue; }
uint64_t SourceTreeFile::byteLength() const noexcept { return byteLengthValue; }
const identity::Sha256Digest& SourceTreeFile::contentDigest() const noexcept {
  return contentDigestValue;
}

void SourceTreeFile::encode(identity::CanonicalEncoder& encoder) const {
  pathValue.encode(encoder);
  encoder.encodeUint64(byteLengthValue);
  encoder.encodeDigest(contentDigestValue);
}

zc::Array<uint8_t> SourceTreeFile::encode() const {
  identity::CanonicalEncoder encoder;
  encode(encoder);
  return encoder.finish();
}

SourceTreeRecord::SourceTreeRecord(zc::Vector<SourceTreeFile>&& files,
                                   const identity::Sha256Digest& digest) noexcept
    : fileValues(zc::mv(files)), digestValue(digest) {}

zc::Maybe<SourceTreeRecord> SourceTreeRecord::from(zc::Vector<SourceTreeFile>&& files) {
  for (size_t index = 1; index < files.size(); ++index) {
    auto current = zc::mv(files[index]);
    size_t insertion = index;
    while (insertion != 0 && encodedLess(current, files[insertion - 1])) {
      files[insertion] = zc::mv(files[insertion - 1]);
      --insertion;
    }
    files[insertion] = zc::mv(current);
  }
  for (size_t index = 1; index < files.size(); ++index) {
    if (encodePath(files[index - 1].path()).asPtr() == encodePath(files[index].path()).asPtr()) {
      return zc::none;
    }
  }
  ZC_IF_SOME(digest, computeTreeDigest(files)) { return SourceTreeRecord(zc::mv(files), digest); }
  return zc::none;
}

SourceTreeRecord SourceTreeRecord::clone() const {
  zc::Vector<SourceTreeFile> files;
  for (const auto& file : fileValues) { files.add(file.clone()); }
  return SourceTreeRecord(zc::mv(files), digestValue);
}

zc::ArrayPtr<const SourceTreeFile> SourceTreeRecord::files() const noexcept { return fileValues; }
const identity::Sha256Digest& SourceTreeRecord::digest() const noexcept { return digestValue; }

}  // namespace zomlang::compiler::driver::package
