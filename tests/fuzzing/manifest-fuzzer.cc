// Copyright (c) 2026 Zode.Z. All rights reserved
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

#include <cstddef>
#include <cstdint>

#include "compiler/identity/canonical/canonical-scalar.h"
#include "compiler/identity/key/package-key.h"
#include "compiler/package/lockfile.h"
#include "compiler/package/manifest-parser.h"
#include "compiler/package/source-inventory.h"
#include "zc/core/array.h"
#include "zc/core/debug.h"
#include "zc/core/string.h"
#include "zc/core/vector.h"

using namespace zomlang::compiler;
using namespace zomlang::compiler::driver::package;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const auto bytes = zc::arrayPtr(data, size);
  const auto source = zc::heapString(bytes.asChars());

  auto filename = identity::CanonicalPathSegment::fromCanonical("Zom.toml"_zc);
  zc::Vector<identity::CanonicalPathSegment> segments;
  segments.add(zc::mv(ZC_REQUIRE_NONNULL(filename)));
  auto path = identity::CanonicalWorkspaceRelativePath::from(0, zc::mv(segments));
  auto inventory = PackageSourceInventory::from({});

  // Both production parsers consume bytes directly. The manifest uses a fixed
  // source inventory so it can validate its schema without reading disk.
  ManifestParser parser;
  (void)parser.parseWorkspaceManifest(zc::mv(path), source, ZC_REQUIRE_NONNULL(inventory));
  (void)LockfileCodec::parse(bytes);
  return 0;
}
