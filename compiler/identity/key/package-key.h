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

#pragma once

#include <cstdint>

#include "compiler/identity/canonical/canonical-scalar.h"
#include "compiler/identity/canonical/canonical-url.h"
#include "compiler/identity/canonical/sorted-feature-set.h"
#include "compiler/identity/crypto/sha256.h"
#include "compiler/identity/semantic/semantic-version.h"
#include "zc/core/array.h"
#include "zc/core/common.h"
#include "zc/core/one-of.h"
#include "zc/core/vector.h"

namespace zomlang::compiler::identity {

class CanonicalDecoder;
class CanonicalEncoder;

/// \brief Package-root-relative path in canonical declaration order.
class CanonicalRelativePath final {
public:
  CanonicalRelativePath(CanonicalRelativePath&&) noexcept = default;
  CanonicalRelativePath& operator=(CanonicalRelativePath&&) noexcept = default;
  ZC_DISALLOW_COPY(CanonicalRelativePath);

  ZC_NODISCARD static CanonicalRelativePath from(zc::Vector<CanonicalPathSegment>&& segments);
  ZC_NODISCARD static zc::Maybe<CanonicalRelativePath> decodeCanonical(CanonicalDecoder& decoder);
  ZC_NODISCARD CanonicalRelativePath clone() const;
  /// \brief Clones this path into storage owned by `resource`.
  /// \param resource Resource that must outlive the returned path.
  /// \return A byte-identical path owned by `resource`.
  ZC_NODISCARD CanonicalRelativePath clone(zc::MemoryResource& resource) const;
  ZC_NODISCARD zc::ArrayPtr<const CanonicalPathSegment> segments() const noexcept;
  void encode(CanonicalEncoder& encoder) const;
  bool operator==(const CanonicalRelativePath& other) const noexcept;

private:
  explicit CanonicalRelativePath(zc::Vector<CanonicalPathSegment>&& canonical) noexcept;

  zc::Vector<CanonicalPathSegment> value;
};

/// \brief Workspace-relative canonical path with explicit leading parent count.
class CanonicalWorkspaceRelativePath final {
public:
  CanonicalWorkspaceRelativePath(CanonicalWorkspaceRelativePath&&) noexcept = default;
  CanonicalWorkspaceRelativePath& operator=(CanonicalWorkspaceRelativePath&&) noexcept = default;
  ZC_DISALLOW_COPY(CanonicalWorkspaceRelativePath);

  ZC_NODISCARD static CanonicalWorkspaceRelativePath from(
      uint32_t leadingParentCount, zc::Vector<CanonicalPathSegment>&& segments);
  ZC_NODISCARD static zc::Maybe<CanonicalWorkspaceRelativePath> decodeCanonical(
      CanonicalDecoder& decoder);
  ZC_NODISCARD CanonicalWorkspaceRelativePath clone() const;
  /// \brief Clones this workspace path into storage owned by `resource`.
  /// \param resource Resource that must outlive the returned path.
  /// \return A byte-identical workspace path owned by `resource`.
  ZC_NODISCARD CanonicalWorkspaceRelativePath clone(zc::MemoryResource& resource) const;
  ZC_NODISCARD uint32_t leadingParents() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const CanonicalPathSegment> segments() const noexcept;
  void encode(CanonicalEncoder& encoder) const;
  bool operator==(const CanonicalWorkspaceRelativePath& other) const noexcept;

private:
  CanonicalWorkspaceRelativePath(uint32_t leadingParentCount,
                                 zc::Vector<CanonicalPathSegment>&& canonical) noexcept;

  uint32_t parentCount;
  zc::Vector<CanonicalPathSegment> value;
};

enum class VcsRevisionAlgorithm : uint8_t { Sha1 = 0x01, Sha256 = 0x02 };

/// \brief Immutable VCS content revision with a closed digest algorithm.
class VcsRevision final {
public:
  VcsRevision(VcsRevision&&) noexcept = default;
  VcsRevision& operator=(VcsRevision&&) noexcept = default;
  ZC_DISALLOW_COPY(VcsRevision);

  ZC_NODISCARD static zc::Maybe<VcsRevision> from(VcsRevisionAlgorithm algorithm,
                                                  zc::ArrayPtr<const uint8_t> digest);
  ZC_NODISCARD static zc::Maybe<VcsRevision> decodeCanonical(CanonicalDecoder& decoder);
  ZC_NODISCARD VcsRevision clone() const;
  /// \brief Clones this revision into storage owned by `resource`.
  /// \param resource Resource that must outlive the returned revision.
  /// \return A byte-identical revision owned by `resource`.
  ZC_NODISCARD VcsRevision clone(zc::MemoryResource& resource) const;
  ZC_NODISCARD VcsRevisionAlgorithm algorithm() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const uint8_t> digest() const noexcept;
  void encode(CanonicalEncoder& encoder) const;
  bool operator==(const VcsRevision& other) const noexcept;

private:
  VcsRevision(VcsRevisionAlgorithm algorithm, zc::Array<uint8_t>&& digest) noexcept;

  VcsRevisionAlgorithm algorithmValue;
  zc::Array<uint8_t> digestValue;
};

/// \brief Canonical registry identity without aliases or credentials.
class RegistryIdentity final {
public:
  RegistryIdentity(RegistryIdentity&&) noexcept = default;
  RegistryIdentity& operator=(RegistryIdentity&&) noexcept = default;
  ZC_DISALLOW_COPY(RegistryIdentity);

  ZC_NODISCARD static RegistryIdentity from(CanonicalUrl&& indexUrl,
                                            const Sha256Digest& trustDomain);
  ZC_NODISCARD static zc::Maybe<RegistryIdentity> decodeCanonical(CanonicalDecoder& decoder);
  ZC_NODISCARD RegistryIdentity clone() const;
  /// \brief Clones this registry identity into storage owned by `resource`.
  /// \param resource Resource that must outlive the returned identity.
  /// \return A byte-identical registry identity owned by `resource`.
  ZC_NODISCARD RegistryIdentity clone(zc::MemoryResource& resource) const;
  ZC_NODISCARD const CanonicalUrl& indexUrl() const noexcept;
  ZC_NODISCARD const Sha256Digest& trustDomain() const noexcept;
  void encode(CanonicalEncoder& encoder) const;
  bool operator==(const RegistryIdentity& other) const noexcept = default;

private:
  RegistryIdentity(CanonicalUrl&& indexUrl, const Sha256Digest& trustDomain) noexcept;

  CanonicalUrl url;
  Sha256Digest trust;
};

struct RegistryPackageSource final {
  RegistryIdentity registry;
};

struct VcsPackageSource final {
  CanonicalUrl repository;
  VcsRevision revision;
  CanonicalRelativePath subdirectory;
};

struct LocalPathPackageSource final {
  CanonicalWorkspaceRelativePath canonicalPath;
};

enum class PackageSourceKind : uint8_t { Registry = 0x01, Vcs = 0x02, LocalPath = 0x03 };

/// \brief Closed package-source union used by package identity.
class CanonicalPackageSource final {
public:
  CanonicalPackageSource(CanonicalPackageSource&&) noexcept = default;
  CanonicalPackageSource& operator=(CanonicalPackageSource&&) noexcept = default;
  ZC_DISALLOW_COPY(CanonicalPackageSource);

  ZC_NODISCARD static CanonicalPackageSource registry(RegistryIdentity&& value);
  ZC_NODISCARD static CanonicalPackageSource vcs(CanonicalUrl&& repository, VcsRevision&& revision,
                                                 CanonicalRelativePath&& subdirectory);
  ZC_NODISCARD static CanonicalPackageSource localPath(CanonicalWorkspaceRelativePath&& value);
  ZC_NODISCARD static zc::Maybe<CanonicalPackageSource> decodeCanonical(CanonicalDecoder& decoder);
  ZC_NODISCARD CanonicalPackageSource clone() const;
  /// \brief Clones this source into storage owned by `resource`.
  /// \param resource Resource that must outlive the returned source.
  /// \return A byte-identical source owned by `resource`.
  ZC_NODISCARD CanonicalPackageSource clone(zc::MemoryResource& resource) const;
  ZC_NODISCARD PackageSourceKind kind() const noexcept;
  /// \pre `kind() == PackageSourceKind::Registry`.
  ZC_NODISCARD const RegistryIdentity& registryIdentity() const;
  /// \pre `kind() == PackageSourceKind::Vcs`.
  ZC_NODISCARD const CanonicalUrl& vcsRepository() const;
  /// \pre `kind() == PackageSourceKind::Vcs`.
  ZC_NODISCARD const VcsRevision& vcsRevision() const;
  /// \pre `kind() == PackageSourceKind::Vcs`.
  ZC_NODISCARD const CanonicalRelativePath& vcsSubdirectory() const;
  /// \pre `kind() == PackageSourceKind::LocalPath`.
  ZC_NODISCARD const CanonicalWorkspaceRelativePath& localPath() const;
  void encode(CanonicalEncoder& encoder) const;
  bool operator==(const CanonicalPackageSource& other) const noexcept;

private:
  explicit CanonicalPackageSource(RegistryPackageSource&& value) noexcept;
  explicit CanonicalPackageSource(VcsPackageSource&& value) noexcept;
  explicit CanonicalPackageSource(LocalPathPackageSource&& value) noexcept;

  zc::OneOf<RegistryPackageSource, VcsPackageSource, LocalPathPackageSource> value;
};

/// \brief Canonical package coordinate with a resolved version and no feature activation.
class PackageBaseKey final {
public:
  PackageBaseKey(PackageBaseKey&&) noexcept = default;
  PackageBaseKey& operator=(PackageBaseKey&&) noexcept = default;
  ZC_DISALLOW_COPY(PackageBaseKey);

  ZC_NODISCARD static PackageBaseKey from(CanonicalPackageSource&& source, PackageName&& name,
                                          ResolvedVersion&& version);
  ZC_NODISCARD static zc::Maybe<PackageBaseKey> decodeCanonical(CanonicalDecoder& decoder);
  ZC_NODISCARD PackageBaseKey clone() const;
  /// \brief Clones this package coordinate into storage owned by `resource`.
  /// \param resource Resource that must outlive the returned coordinate.
  /// \return A byte-identical package coordinate owned by `resource`.
  ZC_NODISCARD PackageBaseKey clone(zc::MemoryResource& resource) const;
  ZC_NODISCARD const CanonicalPackageSource& source() const noexcept;
  ZC_NODISCARD zc::StringPtr name() const noexcept;
  ZC_NODISCARD zc::StringPtr version() const noexcept;
  void encode(CanonicalEncoder& encoder) const;
  ZC_NODISCARD zc::Array<uint8_t> encode() const;

private:
  PackageBaseKey(CanonicalPackageSource&& source, PackageName&& name,
                 ResolvedVersion&& version) noexcept;

  CanonicalPackageSource sourceValue;
  PackageName nameValue;
  ResolvedVersion versionValue;
};

/// \brief Complete canonical package identity key.
class PackageKey final {
public:
  PackageKey(PackageKey&&) noexcept = default;
  PackageKey& operator=(PackageKey&&) noexcept = default;
  ZC_DISALLOW_COPY(PackageKey);

  ZC_NODISCARD static PackageKey from(CanonicalPackageSource&& source, PackageName&& name,
                                      ResolvedVersion&& version,
                                      SortedFeatureSet&& enabledFeatures);
  ZC_NODISCARD static zc::Maybe<PackageKey> decodeCanonical(CanonicalDecoder& decoder);
  ZC_NODISCARD PackageKey clone() const;
  /// \brief Clones this package key into storage owned by `resource`.
  /// \param resource Resource that must outlive the returned key.
  /// \return A byte-identical package key owned by `resource`.
  ZC_NODISCARD PackageKey clone(zc::MemoryResource& resource) const;
  ZC_NODISCARD const CanonicalPackageSource& source() const noexcept;
  ZC_NODISCARD zc::StringPtr name() const noexcept;
  ZC_NODISCARD zc::StringPtr version() const noexcept;
  ZC_NODISCARD zc::ArrayPtr<const FeatureName> features() const noexcept;
  void encode(CanonicalEncoder& encoder) const;
  ZC_NODISCARD zc::Array<uint8_t> encode() const;
  bool operator==(const PackageKey& other) const noexcept;

private:
  PackageKey(CanonicalPackageSource&& source, PackageName&& name, ResolvedVersion&& version,
             SortedFeatureSet&& enabledFeatures) noexcept;

  CanonicalPackageSource sourceValue;
  PackageName nameValue;
  ResolvedVersion versionValue;
  SortedFeatureSet featureValue;
};

enum class DependencyDomain : uint8_t { Target = 0x01, Development = 0x02, Build = 0x03 };

/// \brief Canonical resolved package dependency edge.
class PackageDependencyEdgeKey final {
public:
  PackageDependencyEdgeKey(PackageDependencyEdgeKey&&) noexcept = default;
  PackageDependencyEdgeKey& operator=(PackageDependencyEdgeKey&&) noexcept = default;
  ZC_DISALLOW_COPY(PackageDependencyEdgeKey);

  ZC_NODISCARD static zc::Maybe<PackageDependencyEdgeKey> from(PackageKey&& consumer,
                                                               DependencyAlias&& alias,
                                                               DependencyDomain domain,
                                                               PackageKey&& provider);
  ZC_NODISCARD static zc::Maybe<PackageDependencyEdgeKey> decodeCanonical(
      CanonicalDecoder& decoder);
  ZC_NODISCARD PackageDependencyEdgeKey clone() const;
  /// \brief Clones this dependency edge into storage owned by `resource`.
  /// \param resource Resource that must outlive the returned edge.
  /// \return A byte-identical dependency edge owned by `resource`.
  ZC_NODISCARD PackageDependencyEdgeKey clone(zc::MemoryResource& resource) const;
  ZC_NODISCARD const PackageKey& consumer() const noexcept;
  ZC_NODISCARD zc::StringPtr alias() const noexcept;
  ZC_NODISCARD DependencyDomain domain() const noexcept;
  ZC_NODISCARD const PackageKey& provider() const noexcept;
  void encode(CanonicalEncoder& encoder) const;
  ZC_NODISCARD zc::Array<uint8_t> encode() const;

private:
  PackageDependencyEdgeKey(PackageKey&& consumer, DependencyAlias&& alias, DependencyDomain domain,
                           PackageKey&& provider) noexcept;

  PackageKey consumerValue;
  DependencyAlias aliasValue;
  DependencyDomain domainValue;
  PackageKey providerValue;
};

}  // namespace zomlang::compiler::identity
