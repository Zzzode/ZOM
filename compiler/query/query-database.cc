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

#include "compiler/query/query-database.h"

#include "compiler/basic/thread-pool.h"
#include "compiler/identity/crypto/sha256.h"
#include "zc/core/debug.h"
#include "zc/core/exception.h"
#include "zc/core/map.h"
#include "zc/core/mutex.h"
#include "zc/core/refcount.h"
// zc has no general sorting algorithm or atomic scalar.
#include <algorithm>
#include <atomic>

namespace zomlang::compiler::query {
namespace {

void appendUint32(zc::Vector<uint8_t>& bytes, uint32_t value) {
  bytes.add(static_cast<uint8_t>(value >> 24));
  bytes.add(static_cast<uint8_t>(value >> 16));
  bytes.add(static_cast<uint8_t>(value >> 8));
  bytes.add(static_cast<uint8_t>(value));
}

Durability lowerDurability(Durability left, Durability right) noexcept {
  return static_cast<uint8_t>(left) < static_cast<uint8_t>(right) ? left : right;
}

bool isCanonicalDomain(zc::StringPtr domain) {
  if (domain.size() == 0 || domain.size() > UINT32_MAX) { return false; }
  for (char value : domain) {
    const bool lowercase = value >= 'a' && value <= 'z';
    const bool digit = value >= '0' && value <= '9';
    if (!lowercase && !digit && value != '.' && value != '-') { return false; }
  }
  return true;
}

bool isPrintableAscii(zc::StringPtr value) {
  if (value.size() == 0) { return false; }
  for (char character : value) {
    if (character < 0x20 || character > 0x7e) { return false; }
  }
  return true;
}

bool descriptorMetadataIsValid(const QueryDescriptorInventoryRow& row) {
  if (!isPrintableAscii(row.descriptorType) || !isPrintableAscii(row.name) ||
      !isCanonicalDomain(row.domain) || !isPrintableAscii(row.ownerPathFamily) ||
      row.equality != QueryEqualityPolicy::CanonicalBytes ||
      row.cycle != QueryCyclePolicy::Reject || row.cost != QueryCostClass::Linear) {
    return false;
  }
  switch (row.kind) {
    case QueryDescriptorKind::Input:
      return row.reuse == ReuseClass::Input && row.retention == RetentionClass::Retained &&
             row.admission == CapabilityAdmission::AnySnapshot &&
             row.failureProjection == FinalFailureProjection::None;
    case QueryDescriptorKind::Semantic:
      return (row.reuse == ReuseClass::Semantic || row.reuse == ReuseClass::Persisted) &&
             row.durability == Durability::Frozen &&
             row.admission == CapabilityAdmission::AnySnapshot &&
             row.failureProjection == FinalFailureProjection::None &&
             row.role == QueryDescriptorRole::Ordinary;
    case QueryDescriptorKind::RevisionLocalCapability:
      return row.reuse == ReuseClass::RevisionLocal && row.retention == RetentionClass::Retained &&
             row.durability == Durability::Frozen && row.role == QueryDescriptorRole::Ordinary &&
             (row.admission == CapabilityAdmission::FinalSealedSnapshot ||
              row.failureProjection == FinalFailureProjection::None);
  }
  return false;
}

bool descriptorRowsEqual(const QueryDescriptorInventoryRow& left,
                         const QueryDescriptorInventoryRow& right) {
  return left.ordinal == right.ordinal && left.descriptorType == right.descriptorType &&
         left.name == right.name && left.domain == right.domain && left.kind == right.kind &&
         left.role == right.role && left.reuse == right.reuse &&
         left.retention == right.retention && left.durability == right.durability &&
         left.equality == right.equality && left.cycle == right.cycle && left.cost == right.cost &&
         left.admission == right.admission && left.failureProjection == right.failureProjection &&
         left.ownerPathFamily == right.ownerPathFamily;
}

struct QueryIndexKey final {
  explicit QueryIndexKey(const CanonicalQueryKey& key) : kind(key.kind().value()) {
    const auto bytes = key.fingerprint().bytes();
    for (size_t index = 0; index < 8; ++index) {
      high = (high << 8) | bytes[index];
      low = (low << 8) | bytes[index + 8];
    }
  }

  bool operator==(const QueryIndexKey&) const = default;
  auto hashCode() const { return zc::hashCode(kind, high, low); }

  uint32_t kind;
  uint64_t high = 0;
  uint64_t low = 0;
};

class CancellationState final : public zc::AtomicRefcounted {
public:
  using Callback = zc::Function<void()>;

  uint64_t subscribe(Callback&& callback) const {
    auto locked = observers.lockExclusive();
    if (cancelled.load()) {
      locked.release();
      callback();
      return 0;
    }
    const uint64_t id = ++locked->nextId;
    ZC_IREQUIRE(id != 0, "cancellation observer id exhausted");
    locked->callbacks.insert(id, zc::mv(callback));
    return id;
  }

  void unsubscribe(uint64_t id) const {
    if (id != 0 && !cancelled.load()) { observers.lockExclusive()->callbacks.erase(id); }
  }

  void cancel() const {
    if (cancelled.exchange(true)) { return; }
    zc::HashMap<uint64_t, Callback> callbacks;
    {
      auto locked = observers.lockExclusive();
      callbacks = zc::mv(locked->callbacks);
    }
    // Notify outside the registry lock. A callback may cancel a dependent flight.
    for (auto& entry : callbacks) { entry.value(); }
  }

  mutable std::atomic<bool> cancelled{false};

private:
  struct Observers final {
    uint64_t nextId = 0;
    zc::HashMap<uint64_t, Callback> callbacks;
  };
  zc::MutexGuarded<Observers> observers;
};

class CancellationRegistration final {
public:
  CancellationRegistration(zc::Arc<CancellationState>&& state,
                           CancellationState::Callback&& callback)
      : state(zc::mv(state)), id(this->state->subscribe(zc::mv(callback))) {}
  CancellationRegistration(CancellationRegistration&& other) noexcept = default;
  ZC_DISALLOW_COPY(CancellationRegistration);
  ~CancellationRegistration() noexcept(false) {
    if (state != nullptr) { state->unsubscribe(id); }
  }

private:
  zc::Arc<CancellationState> state;
  uint64_t id;
};

struct InputVersion final {
  QueryValue value;
  Durability durability;
};

class MemoValue final : public zc::AtomicRefcounted {
public:
  explicit MemoValue(QueryRequestResult&& result) : result(zc::mv(result)) {}

  QueryRequestResult result;
};

class MemoDependencies final : public zc::AtomicRefcounted {
public:
  explicit MemoDependencies(zc::Vector<DependencyGroup>&& groups) : groups(zc::mv(groups)) {}

  zc::Vector<DependencyGroup> groups;
};

class GreenHits final : public zc::AtomicRefcounted {
public:
  mutable std::atomic<size_t> count{0};
};

class FinalSealAdmission;

struct Memo final {
  Memo clone() const;

  zc::Arc<MemoValue> value;
  MemoMetadata metadata;
  zc::Arc<MemoDependencies> dependencies;
  zc::Arc<GreenHits> greenHits;
  zc::Arc<const FinalSealAdmission> admission;
};

template <typename Value>
struct QueryHistory final {
  struct Version final {
    DatabaseRevision revision;
    Value value;
  };

  explicit QueryHistory(CanonicalQueryKey&& key) : key(zc::mv(key)) {}

  zc::Maybe<const Version&> at(DatabaseRevision revision) const {
    if (versions.empty()) { return zc::none; }
    if (versions.back().revision <= revision) { return versions.back(); }
    const auto after = std::upper_bound(
        versions.begin(), versions.end(), revision,
        [](DatabaseRevision target, const Version& entry) { return target < entry.revision; });
    if (after == versions.begin()) { return zc::none; }
    return *(after - 1);
  }

  // Keep the entry visible to the oldest live snapshot and every newer version. Prune on
  // writes to this key so an unrelated input transaction never sweeps query history.
  void pruneBefore(DatabaseRevision floor) {
    if (versions.size() < 2 || versions[1].revision > floor) { return; }
    const auto after = std::upper_bound(
        versions.begin(), versions.end(), floor,
        [](DatabaseRevision target, const Version& entry) { return target < entry.revision; });
    const size_t removed = static_cast<size_t>(after - versions.begin()) - 1;
    for (size_t index = removed; index < versions.size(); ++index) {
      versions[index - removed] = zc::mv(versions[index]);
    }
    versions.truncate(versions.size() - removed);
  }

  void set(DatabaseRevision revision, Value&& value) {
    if (versions.empty() || versions.back().revision < revision) {
      versions.add(Version{revision, zc::mv(value)});
      return;
    }
    auto atRevision = std::lower_bound(
        versions.begin(), versions.end(), revision,
        [](const Version& entry, DatabaseRevision target) { return entry.revision < target; });
    if (atRevision->revision == revision) {
      atRevision->value = zc::mv(value);
      return;
    }
    versions.insert(static_cast<size_t>(atRevision - versions.begin()),
                    Version{revision, zc::mv(value)});
  }

  CanonicalQueryKey key;
  zc::Vector<Version> versions;
};

template <typename Value>
using QueryHistories = zc::HashMap<QueryIndexKey, QueryHistory<Value>>;

template <typename Value>
zc::Maybe<const typename QueryHistory<Value>::Version&> findVersion(
    const QueryHistories<Value>& histories, const CanonicalQueryKey& key, DatabaseRevision revision,
    bool& collision) {
  ZC_IF_SOME(history, histories.find(QueryIndexKey(key))) {
    collision = history.key != key;
    if (!collision) { return history.at(revision); }
  }
  return zc::none;
}

template <typename Value>
QueryHistory<Value>& historyFor(QueryHistories<Value>& histories, const CanonicalQueryKey& key) {
  QueryIndexKey index(key);
  auto& history = histories.findOrCreate(index, [&]() {
    return typename QueryHistories<Value>::Entry{index, QueryHistory<Value>(key.clone())};
  });
  ZC_IREQUIRE(history.key == key, "query fingerprint collision during publication");
  return history;
}

struct RevisionData final {
  DatabaseRevision oldestSnapshot() const {
    ZC_IREQUIRE(snapshots.size() != 0, "query revision store has no live snapshot");
    return snapshots.begin()->key;
  }

  QueryHistories<InputVersion> inputs;
  QueryHistories<Memo> memos;
  zc::TreeMap<DatabaseRevision, bool> snapshots;
};

using RevisionStore = zc::MutexGuarded<RevisionData>;

bool replaceMemo(RevisionStore& store, const CanonicalQueryKey& key, Memo&& memo) {
  auto locked = store.lockExclusive();
  ZC_IF_SOME(existing, locked->memos.find(QueryIndexKey(key))) {
    if (existing.key != key) { return false; }
  }
  auto& history = historyFor(locked->memos, key);
  const auto revision = memo.metadata.verifiedAt();
  ZC_IF_SOME(existing, history.at(revision)) {
    if (existing.revision == revision) { memo.greenHits = existing.value.greenHits.addRef(); }
  }
  history.pruneBefore(locked->oldestSnapshot());
  history.set(revision, zc::mv(memo));
  return true;
}

struct DetailedDemand final {
  DetailedDemand(QueryRequestResult&& result, MemoMetadata metadata)
      : result(zc::mv(result)), metadata(metadata) {}

  QueryRequestResult result;
  MemoMetadata metadata;
};

class FlightInterests final : public zc::AtomicRefcounted {
public:
  bool add() const {
    size_t count = active.load();
    while (count != kCancelled) {
      ZC_IREQUIRE(count < kCancelled - 1, "query flight requester count exhausted");
      if (active.compare_exchange_weak(count, count + 1)) { return true; }
    }
    return false;
  }

  void cancelInterest() const {
    size_t count = active.load();
    for (;;) {
      ZC_IREQUIRE(count != 0 && count != kCancelled, "query flight requester count underflow");
      if (active.compare_exchange_weak(count, count == 1 ? kCancelled : count - 1)) {
        if (count == 1) { aggregate->cancel(); }
        return;
      }
    }
  }

  zc::Arc<CancellationState> aggregate = zc::arc<CancellationState>();

private:
  static constexpr size_t kCancelled = zc::maxValue;
  mutable std::atomic<size_t> active{0};
};

class Flight final : public zc::AtomicRefcounted {
public:
  explicit Flight(CanonicalQueryKey&& key) : key(zc::mv(key)) {}

  bool addRequester(zc::Arc<CancellationState>&& requester) const {
    if (!interests->add()) { return false; }
    registrations.lockExclusive()->add(
        zc::mv(requester), [interests = interests.addRef()] { interests->cancelInterest(); });
    return true;
  }

  bool isCancelled() const { return interests->aggregate->cancelled.load(); }

  CanonicalQueryKey key;
  zc::Arc<FlightInterests> interests = zc::arc<FlightInterests>();
  zc::MutexGuarded<zc::Maybe<DetailedDemand>> result{zc::none};

private:
  zc::MutexGuarded<zc::Vector<CancellationRegistration>> registrations;
};

struct WaitGraph final {
  using Edges = zc::HashMap<QueryIndexKey, size_t>;

  void add(QueryIndexKey from, QueryIndexKey to) {
    auto& edges =
        edgesFrom.findOrCreate(from, [&]() { return decltype(edgesFrom)::Entry{from, Edges()}; });
    ++edges.findOrCreate(to, [&]() { return Edges::Entry{to, 0}; });
  }

  void remove(QueryIndexKey from, QueryIndexKey to) {
    auto& edges = ZC_REQUIRE_NONNULL(edgesFrom.find(from));
    auto& count = ZC_REQUIRE_NONNULL(edges.find(to));
    if (--count == 0) { edges.erase(to); }
    if (edges.size() == 0) { edgesFrom.erase(from); }
  }

  bool reaches(QueryIndexKey from, QueryIndexKey target) const {
    zc::HashSet<QueryIndexKey> visited;
    zc::Vector<QueryIndexKey> pending;
    pending.add(from);
    while (!pending.empty()) {
      auto current = pending.back();
      pending.removeLast();
      if (current == target) { return true; }
      if (visited.contains(current)) { continue; }
      visited.insert(current);
      ZC_IF_SOME(edges, edgesFrom.find(current)) {
        for (const auto& edge : edges) { pending.add(edge.key); }
      }
    }
    return false;
  }

private:
  zc::HashMap<QueryIndexKey, Edges> edgesFrom;
};

struct SnapshotRuntime final {
  zc::HashMap<QueryIndexKey, zc::Arc<Flight>> flights;
  WaitGraph waitGraph;
  zc::Vector<QueryEvent> events;
};

class SnapshotState final : public zc::AtomicRefcounted {
public:
  SnapshotState(QueryDatabaseIdentity&& database, DatabaseRevision revision,
                zc::ArrayPtr<const DatabaseRevision> changes,
                zc::Arc<SemanticContextCapabilityArena>&& semanticContextArena,
                RevisionStore& store);
  ~SnapshotState() noexcept(false);

  QueryDatabaseIdentity database;
  DatabaseRevision revision;
  DatabaseRevision lastChanged[4];
  zc::Arc<SnapshotCapabilityArena> capabilityArena;
  RevisionStore& store;
  zc::MutexGuarded<SnapshotRuntime> runtime;
  zc::MutexGuarded<zc::Arc<const FinalSealAdmission>> admission;
};

struct RegisteredKind final {
  RegisteredKind(const QueryDescriptorInventoryRow& descriptor,
                 QueryDatabase::ErasedKeyValidator&& keyValidator,
                 zc::Maybe<QueryDatabase::ErasedProvider>&& provider,
                 zc::Maybe<QueryDatabase::ErasedVerifier>&& verifier,
                 zc::Maybe<QueryDatabase::ErasedCapabilityEvaluator>&& capabilityEvaluator) noexcept
      : descriptor(descriptor),
        keyValidator(zc::mv(keyValidator)),
        provider(zc::mv(provider)),
        verifier(zc::mv(verifier)),
        capabilityEvaluator(zc::mv(capabilityEvaluator)) {}

  QueryDescriptorInventoryRow descriptor;
  QueryDatabase::ErasedKeyValidator keyValidator;
  zc::Maybe<QueryDatabase::ErasedProvider> provider;
  zc::Maybe<QueryDatabase::ErasedVerifier> verifier;
  zc::Maybe<QueryDatabase::ErasedCapabilityEvaluator> capabilityEvaluator;
};

struct DescriptorSlot final {
  explicit DescriptorSlot(const QueryDescriptorInventoryRow& expected) : expected(expected) {}

  QueryDescriptorInventoryRow expected;
  zc::Own<const RegisteredKind> registered;
};

class FinalSealAdmission final : public zc::AtomicRefcounted {
public:
  FinalSealAdmission(QueryDatabaseIdentity&& database, DatabaseRevision revision,
                     CanonicalQueryKey&& contextKey, FinalSnapshotClosureKind closureKind,
                     zc::Array<uint8_t>&& finalWitness) noexcept
      : database(zc::mv(database)),
        revision(revision),
        contextKey(zc::mv(contextKey)),
        closureKind(closureKind),
        finalWitness(zc::mv(finalWitness)) {}
  ~FinalSealAdmission() noexcept(false) override = default;
  ZC_DISALLOW_COPY_AND_MOVE(FinalSealAdmission);

  QueryDatabaseIdentity database;
  DatabaseRevision revision;
  CanonicalQueryKey contextKey;
  FinalSnapshotClosureKind closureKind;
  zc::Array<uint8_t> finalWitness;
};

Memo Memo::clone() const {
  return Memo{value.addRef(), metadata, dependencies.addRef(), greenHits.addRef(),
              admission.addRef()};
}

bool sameAdmissionScope(const zc::Arc<const FinalSealAdmission>& previous,
                        const zc::Arc<const FinalSealAdmission>& current) {
  if (previous == nullptr || current == nullptr) { return previous == current; }
  return previous->closureKind == current->closureKind &&
         previous->contextKey == current->contextKey;
}

SnapshotState::SnapshotState(QueryDatabaseIdentity&& database, DatabaseRevision revision,
                             zc::ArrayPtr<const DatabaseRevision> changes,
                             zc::Arc<SemanticContextCapabilityArena>&& semanticContextArena,
                             RevisionStore& store)
    : database(zc::mv(database)),
      revision(revision),
      capabilityArena(zc::arc<SnapshotCapabilityArena>(revision, zc::mv(semanticContextArena))),
      store(store) {
  ZC_IREQUIRE(changes.size() == 4, "snapshot durability revision count is not four");
  for (size_t index = 0; index < 4; ++index) { lastChanged[index] = changes[index]; }
  store.lockExclusive()->snapshots.insert(revision, true);
}

SnapshotState::~SnapshotState() noexcept(false) {
  ZC_IREQUIRE(store.lockExclusive()->snapshots.erase(revision),
              "query snapshot was not registered");
}

struct DatabaseData final {
  DatabaseData(QueryDatabaseIdentity&& database, QueryDatabaseIdentity&& snapshotDatabase,
               QueryDescriptorInventoryRef descriptorInventory,
               zc::Arc<SemanticContextCapabilityArena>&& capabilityArena)
      : database(zc::mv(database)),
        descriptorInventory(descriptorInventory),
        capabilityArena(zc::mv(capabilityArena)),
        current(zc::arc<SnapshotState>(zc::mv(snapshotDatabase), DatabaseRevision(),
                                       zc::arrayPtr(initialLastChanged),
                                       this->capabilityArena.addRef(), store)) {
    ZC_IREQUIRE(isPrintableAscii(descriptorInventory.identity()),
                "query descriptor inventory identity must be printable ASCII");
    ZC_IREQUIRE(descriptorInventory.rows().size() <= UINT32_MAX,
                "query descriptor inventory exceeds the ordinal range");
    zc::HashSet<zc::StringPtr> names;
    for (size_t index = 0; index < descriptorInventory.rows().size(); ++index) {
      const auto& row = descriptorInventory.rows()[index];
      ZC_IREQUIRE(row.ordinal == index, "query descriptor inventory ordinals are not contiguous");
      ZC_IREQUIRE(descriptorMetadataIsValid(row),
                  "query descriptor inventory contains invalid metadata");
      ZC_IREQUIRE(descriptorTypes.find(row.descriptorType) == zc::none,
                  "query descriptor inventory repeats a descriptor type");
      ZC_IREQUIRE(!names.contains(row.name),
                  "query descriptor inventory repeats a descriptor name");
      ZC_IREQUIRE(descriptorDomains.find(row.domain) == zc::none,
                  "query descriptor inventory repeats a descriptor domain");
      descriptorTypes.insert(row.descriptorType, QueryKindId(row.ordinal));
      names.insert(row.name);
      descriptorDomains.insert(row.domain, QueryKindId(row.ordinal));
      descriptors.add(DescriptorSlot(row));
    }
  }

  DatabaseRevision initialLastChanged[4] = {};
  RevisionStore store;
  zc::HashMap<zc::StringPtr, QueryKindId> descriptorTypes;
  zc::HashMap<zc::StringPtr, QueryKindId> descriptorDomains;
  zc::Vector<DescriptorSlot> descriptors;
  QueryDatabaseIdentity database;
  QueryDescriptorInventoryRef descriptorInventory;
  zc::Arc<SemanticContextCapabilityArena> capabilityArena;
  zc::Arc<SnapshotState> current;
  bool registrySealed = false;
  bool transactionOpen = false;
};

struct ParallelDemandData final {
  explicit ParallelDemandData(size_t count) {
    for (size_t index = 0; index < count; ++index) { results.add(zc::none); }
  }

  zc::Vector<zc::Maybe<DetailedDemand>> results;
  size_t completed = 0;
};

class ParallelDemandState final : public zc::AtomicRefcounted {
public:
  explicit ParallelDemandState(size_t count) : data(count) {}

  zc::MutexGuarded<ParallelDemandData> data;
};

class ParallelWork final : public zc::AtomicRefcounted {
public:
  explicit ParallelWork(zc::Function<void()>&& run) : pending(zc::mv(run)) {}

  void runIfUnclaimed() const {
    auto locked = pending.lockExclusive();
    ZC_IF_SOME(task, *locked) {
      auto run = zc::mv(task);
      *locked = zc::none;
      locked.release();
      run();
    }
  }

private:
  zc::MutexGuarded<zc::Maybe<zc::Function<void()>>> pending;
};

struct StagedInput final {
  CanonicalQueryKey key;
  InputVersion version;
  bool changed;
};

bool containsKey(zc::ArrayPtr<const CanonicalQueryKey> keys, const CanonicalQueryKey& key) {
  for (const auto& candidate : keys) {
    if (candidate == key) { return true; }
  }
  return false;
}

QueryEventKind failureEvent(QueryRuntimeFailure failure) {
  switch (failure) {
    case QueryRuntimeFailure::Cancelled:
      return QueryEventKind::Cancelled;
    case QueryRuntimeFailure::Cycle:
      return QueryEventKind::Cycle;
    case QueryRuntimeFailure::VerifierRejected:
      return QueryEventKind::VerifierRejected;
    case QueryRuntimeFailure::UnregisteredKind:
    case QueryRuntimeFailure::InvalidKeyEncoding:
    case QueryRuntimeFailure::MissingInput:
    case QueryRuntimeFailure::ProviderRejected:
    case QueryRuntimeFailure::FingerprintCollision:
    case QueryRuntimeFailure::InvariantViolation:
    case QueryRuntimeFailure::FinalSealRequired:
    case QueryRuntimeFailure::FinalSealMismatch:
    case QueryRuntimeFailure::AllocationFailure:
      return QueryEventKind::RuntimeFailed;
  }
  return QueryEventKind::RuntimeFailed;
}

zc::Arc<const FinalSealAdmission> retainAdmission(
    const zc::Arc<const FinalSealAdmission>& admission) {
  if (admission == nullptr) { return nullptr; }
  return admission.addRef();
}

}  // namespace

struct CancellationSource::Impl final {
  Impl() : state(zc::arc<CancellationState>()) {}
  zc::Arc<CancellationState> state;
};

struct CancellationSource::Token::Impl final {
  explicit Impl(zc::Arc<CancellationState>&& state) : state(zc::mv(state)) {}
  zc::Arc<CancellationState> state;
};

CancellationSource::CancellationSource() : impl(zc::heap<Impl>()) {}
CancellationSource::~CancellationSource() noexcept(false) = default;
CancellationSource::CancellationSource(CancellationSource&&) noexcept = default;
CancellationSource& CancellationSource::operator=(CancellationSource&&) noexcept = default;

CancellationSource::Token CancellationSource::token() const {
  return Token(zc::heap<Token::Impl>(impl->state.addRef()));
}

void CancellationSource::cancel() { impl->state->cancel(); }

CancellationSource::Token::Token(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
CancellationSource::Token::Token(Token&&) noexcept = default;
CancellationSource::Token& CancellationSource::Token::operator=(Token&&) noexcept = default;
CancellationSource::Token::~Token() noexcept(false) = default;

CancellationSource::Token CancellationSource::Token::clone() const {
  return Token(zc::heap<Impl>(impl->state.addRef()));
}

bool CancellationSource::Token::isCancelled() const { return impl->state->cancelled.load(); }

struct QueryDatabase::Impl final {
  Impl(basic::ThreadPool& scheduler, QueryDescriptorInventoryRef descriptorInventory,
       zc::Arc<SemanticContextCapabilityArena>&& capabilityArena) noexcept
      : identity(QueryDatabaseIdentity::create()),
        data(identity.retain(), identity.retain(), descriptorInventory, zc::mv(capabilityArena)),
        scheduler(scheduler) {}

  enum class KeyAdmission : uint8_t { Trusted, Validate };

  QueryDatabaseIdentity identity;
  zc::MutexGuarded<DatabaseData> data;
  std::atomic<size_t> liveBorrowers{0};
  basic::ThreadPool& scheduler;

  void retainBorrower() { liveBorrowers.fetch_add(1, std::memory_order_relaxed); }

  void releaseBorrower() {
    ZC_IREQUIRE(liveBorrowers.fetch_sub(1, std::memory_order_release) != 0,
                "query database borrower count underflow");
  }

  void requireNoBorrowers() const {
    ZC_IREQUIRE(liveBorrowers.load(std::memory_order_acquire) == 0,
                "query database destroyed while wrappers still borrow it");
  }

  static CancellationSource::Token flightCancellation(const Flight& flight) {
    return CancellationSource::Token(
        zc::heap<CancellationSource::Token::Impl>(flight.interests->aggregate.addRef()));
  }

  CanonicalQueryKey makeCanonicalKey(const RegisteredKind& kind,
                                     zc::Array<uint8_t>&& keyBytes) const {
    static constexpr zc::StringPtr fingerprintDomain = "zom.query-key"_zc;
    const auto domain = kind.descriptor.domain;
    zc::Vector<uint8_t> preimage;
    for (char value : fingerprintDomain) { preimage.add(static_cast<uint8_t>(value)); }
    preimage.add(0);
    appendUint32(preimage, static_cast<uint32_t>(domain.size()));
    for (char value : domain) { preimage.add(static_cast<uint8_t>(value)); }
    appendUint32(preimage, static_cast<uint32_t>(keyBytes.size()));
    for (uint8_t value : keyBytes) { preimage.add(value); }
    const auto digest = ZC_REQUIRE_NONNULL(identity::sha256(preimage.asPtr()));
    const auto fingerprint = ZC_REQUIRE_NONNULL(QueryKeyFingerprint::fromBytes(digest.bytes()));
    return CanonicalQueryKey(QueryKindId(kind.descriptor.ordinal), fingerprint, zc::mv(keyBytes));
  }

  zc::Maybe<CanonicalQueryKey> makeKeyInternal(zc::StringPtr domain, zc::Array<uint8_t>&& keyBytes,
                                               QueryRuntimeFailure& failure,
                                               KeyAdmission admission) const {
    failure = QueryRuntimeFailure::UnregisteredKind;
    if (keyBytes.size() > UINT32_MAX) {
      if (admission == KeyAdmission::Validate) {
        failure = QueryRuntimeFailure::InvalidKeyEncoding;
      }
      return zc::none;
    }
    auto registered = findKind(domain);
    if (registered == zc::none) { return zc::none; }
    const auto& descriptor = ZC_REQUIRE_NONNULL(registered);
    if (admission == KeyAdmission::Validate && !descriptor.keyValidator(keyBytes.asPtr())) {
      failure = QueryRuntimeFailure::InvalidKeyEncoding;
      return zc::none;
    }
    return makeCanonicalKey(descriptor, zc::mv(keyBytes));
  }

  zc::Maybe<CanonicalQueryKey> makeKey(zc::StringPtr domain, zc::Array<uint8_t>&& keyBytes,
                                       QueryRuntimeFailure& failure) const {
    return makeKeyInternal(domain, zc::mv(keyBytes), failure, KeyAdmission::Trusted);
  }

  zc::Maybe<CanonicalQueryKey> makeValidatedKey(zc::StringPtr domain, zc::Array<uint8_t>&& keyBytes,
                                                QueryRuntimeFailure& failure) const {
    return makeKeyInternal(domain, zc::mv(keyBytes), failure, KeyAdmission::Validate);
  }

  zc::Maybe<const RegisteredKind&> findKind(zc::StringPtr domain) const {
    auto locked = data.lockShared();
    ZC_IF_SOME(id, locked->descriptorDomains.find(domain)) {
      const auto& registered = locked->descriptors[id.value()].registered;
      if (registered.get() != nullptr) { return *registered; }
    }
    return zc::none;
  }

  const RegisteredKind& kind(QueryKindId id) const {
    auto locked = data.lockShared();
    ZC_IREQUIRE(id.value() < locked->descriptors.size(), "query kind id is out of range");
    const auto& registered = locked->descriptors[id.value()].registered;
    ZC_IREQUIRE(registered.get() != nullptr, "query descriptor slot is not registered");
    // Registration publishes each heap-owned descriptor once. Its address and callbacks stay
    // immutable until database destruction, even if descriptor-slot storage moves.
    return *registered;
  }

  void appendEvent(const SnapshotState& snapshot, const CanonicalQueryKey& key,
                   QueryEventKind kind) {
    auto locked = snapshot.runtime.lockExclusive();
    locked->events.add(QueryEvent(snapshot.revision, key.clone(), kind));
  }

  static QueryRequestResult retainMemoResultAt(const Memo& memo, DatabaseRevision revision) {
    auto result = _query_detail::QueryRequestResultAccess::retain(memo.value->result);
    _query_detail::QueryRequestResultAccess::observeCapabilityAt(result, revision);
    return result;
  }

  DetailedDemand publishMemo(const SnapshotState& snapshot, const CanonicalQueryKey& key,
                             QueryRequestResult&& result, MemoMetadata metadata,
                             zc::Vector<DependencyGroup>&& dependencies, QueryEventKind event,
                             zc::Arc<const FinalSealAdmission>&& admission) {
    const bool stored = replaceMemo(
        snapshot.store, key,
        Memo{zc::arc<MemoValue>(_query_detail::QueryRequestResultAccess::retain(result)), metadata,
             zc::arc<MemoDependencies>(zc::mv(dependencies)), zc::arc<GreenHits>(),
             zc::mv(admission)});
    if (!stored) {
      appendEvent(snapshot, key, QueryEventKind::RuntimeFailed);
      return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                                QueryRuntimeFailure::FingerprintCollision),
                            MemoMetadata());
    }
    appendEvent(snapshot, key, event);
    return DetailedDemand(zc::mv(result), metadata);
  }

  static bool dependencyIsGreen(const DependencyRecord& dependency, const DetailedDemand& current) {
    using Access = _query_detail::QueryRequestResultAccess;
    if (current.metadata.changedAt() != dependency.changedAt()) { return false; }
    ZC_IF_SOME(fingerprint, dependency.publicationFingerprint()) {
      return Access::isCapabilityPublished(current.result) &&
             Access::memoPublicationFingerprint(Access::capabilityMemo(current.result)) ==
                 fingerprint;
    }
    return !Access::isCapabilityPublished(current.result);
  }

  DetailedDemand demand(zc::Arc<SnapshotState> snapshot, CanonicalQueryKey&& key,
                        zc::Vector<CanonicalQueryKey>&& activeChain,
                        const CancellationSource::Token& cancellation, bool allowParallelGroups,
                        zc::Arc<const FinalSealAdmission> admission);

  DetailedDemand probeInput(zc::Arc<SnapshotState> snapshot, CanonicalQueryKey&& key,
                            const CancellationSource::Token& cancellation);

  zc::Vector<DetailedDemand> demandParallel(zc::Arc<SnapshotState> snapshot,
                                            zc::ArrayPtr<const CanonicalQueryKey> keys,
                                            zc::ArrayPtr<const CanonicalQueryKey> activeChain,
                                            zc::Arc<Flight> flight,
                                            zc::Arc<const FinalSealAdmission> admission);

  DetailedDemand execute(zc::Arc<SnapshotState> snapshot, const RegisteredKind& kind,
                         CanonicalQueryKey&& key, zc::Maybe<Memo>&& prior,
                         zc::Vector<CanonicalQueryKey>&& activeChain, zc::Arc<Flight> flight,
                         bool allowParallelGroups, zc::Arc<const FinalSealAdmission> admission);
};

struct QueryContext::Impl final {
  Impl(QueryDatabase::Impl& database, zc::Arc<SnapshotState> snapshot,
       zc::Vector<CanonicalQueryKey>&& activeChain, zc::Arc<Flight> flight,
       bool allowParallelGroups, zc::Arc<const FinalSealAdmission>&& admission) noexcept
      : database(database),
        snapshot(zc::mv(snapshot)),
        activeChain(zc::mv(activeChain)),
        flight(zc::mv(flight)),
        allowParallelGroups(allowParallelGroups),
        admission(zc::mv(admission)) {
    database.retainBorrower();
  }
  ~Impl() noexcept(false) {
    snapshot = nullptr;
    database.releaseBorrower();
  }

  QueryDatabase::Impl& database;
  zc::Arc<SnapshotState> snapshot;
  zc::Vector<CanonicalQueryKey> activeChain;
  zc::Arc<Flight> flight;
  bool allowParallelGroups;
  zc::Arc<const FinalSealAdmission> admission;
  zc::Vector<DependencyGroup> dependencies;
  zc::Vector<zc::Arc<RevisionLocalCapabilityMemoBase>> capabilityDependencies;
  zc::Maybe<QueryRuntimeFailure> failure;
};

struct QuerySnapshot::Impl final {
  Impl(QueryDatabase::Impl& database, zc::Arc<SnapshotState>&& snapshot,
       zc::Arc<const FinalSealAdmission>&& admission) noexcept
      : database(database), snapshot(zc::mv(snapshot)), admission(zc::mv(admission)) {
    database.retainBorrower();
  }
  ~Impl() noexcept(false) {
    snapshot = nullptr;
    database.releaseBorrower();
  }
  QueryDatabase::Impl& database;
  zc::Arc<SnapshotState> snapshot;
  zc::Arc<const FinalSealAdmission> admission;
};

struct InputTransaction::Impl final {
  Impl(QueryDatabase::Impl& database, DatabaseRevision baseRevision, RevisionStore& store)
      : database(database), baseRevision(baseRevision), store(store) {
    database.retainBorrower();
  }
  ~Impl() noexcept(false) { database.releaseBorrower(); }

  InputMutationResult stage(zc::StringPtr domain, zc::Array<uint8_t>&& keyBytes,
                            QueryValue&& value);

  QueryDatabase::Impl& database;
  DatabaseRevision baseRevision;
  RevisionStore& store;
  zc::HashMap<QueryIndexKey, StagedInput> inputs;
  bool closed = false;
};

QueryContext::QueryContext(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
QueryContext::QueryContext(QueryContext&&) noexcept = default;
QueryContext& QueryContext::operator=(QueryContext&&) noexcept = default;
QueryContext::~QueryContext() noexcept(false) = default;

bool QueryContext::isCancelled() const { return impl->flight->isCancelled(); }

const QueryDatabaseIdentity& QueryContext::databaseIdentity() const {
  return impl->snapshot->database;
}

DatabaseRevision QueryContext::snapshotRevision() const noexcept {
  return impl->snapshot->revision;
}

zc::Maybe<QueryRuntimeFailure> QueryContext::inheritedFinalAdmissionFailure() const {
  if (impl->admission == nullptr) { return QueryRuntimeFailure::FinalSealRequired; }
  if (impl->admission->database != impl->snapshot->database ||
      impl->admission->revision != impl->snapshot->revision) {
    return QueryRuntimeFailure::FinalSealMismatch;
  }
  return zc::none;
}

FinalSnapshotClosureKind QueryContext::finalSnapshotClosureKind() const {
  ZC_IREQUIRE(impl->admission != nullptr, "final closure kind requires final admission");
  return impl->admission->closureKind;
}

const SemanticContextCapabilityResources& QueryContext::semanticContextResources() const {
  return impl->snapshot->capabilityArena->resources();
}

zc::Maybe<QueryRuntimeFailure> QueryContext::capabilityPublicationFailure() const {
  if (impl->failure != zc::none) { return ZC_REQUIRE_NONNULL(impl->failure); }
  if (impl->flight->isCancelled()) { return QueryRuntimeFailure::Cancelled; }
  return zc::none;
}

QueryRequestResult QueryContext::publishCapability(
    zc::Own<_query_detail::CapabilityMemoBuilderBase>&& builder) {
  ZC_IF_SOME(failure, capabilityPublicationFailure()) {
    return _query_detail::QueryRequestResultAccess::runtimeRejected(failure);
  }
  ZC_IREQUIRE(impl->activeChain.size() != 0, "capability publication has no active query key");
  auto memo = builder->publish(impl->snapshot->database.retain(), impl->activeChain.back().clone(),
                               impl->snapshot->revision, impl->snapshot->capabilityArena.addRef(),
                               zc::mv(impl->capabilityDependencies));
  return _query_detail::QueryRequestResultAccess::capabilityPublished(zc::mv(memo));
}

zc::Vector<DetailedDemand> QueryDatabase::Impl::demandParallel(
    zc::Arc<SnapshotState> snapshot, zc::ArrayPtr<const CanonicalQueryKey> keys,
    zc::ArrayPtr<const CanonicalQueryKey> activeChain, zc::Arc<Flight> flight,
    zc::Arc<const FinalSealAdmission> admission) {
  auto state = zc::arc<ParallelDemandState>(keys.size());
  zc::Vector<zc::Arc<ParallelWork>> work;
  work.reserve(keys.size());
  const auto runAvailable = [&] {
    // Workers take queued jobs from the front. Help from the other end so a group can
    // finish even if every worker is joining the asynchronous caller's enclosing flight.
    for (size_t index = work.size(); index > 0; --index) { work[index - 1]->runIfUnclaimed(); }
  };
  // Pending tasks borrow the database. Drain any submitted work if scheduling throws.
  ZC_DEFER(if (work.size() < keys.size()) {
    runAvailable();
    auto locked = state->data.lockExclusive();
    locked.wait(
        [count = work.size()](const ParallelDemandData& data) { return data.completed == count; });
  });
  for (size_t index = 0; index < keys.size(); ++index) {
    zc::Vector<CanonicalQueryKey> chain;
    for (const auto& active : activeChain) { chain.add(active.clone()); }
    auto cancellation = flightCancellation(*flight.get());
    auto job = zc::arc<ParallelWork>([&database = *this, snapshot = snapshot.addRef(),
                                      key = keys[index].clone(), chain = zc::mv(chain),
                                      cancellation = zc::mv(cancellation), state = state.addRef(),
                                      admission = retainAdmission(admission), index]() mutable {
      zc::Maybe<DetailedDemand> outcome;
      auto exception = zc::runCatchingExceptions([&]() {
        outcome = database.demand(zc::mv(snapshot), zc::mv(key), zc::mv(chain), cancellation, false,
                                  zc::mv(admission));
      });
      if (exception != zc::none) {
        outcome = DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                                     QueryRuntimeFailure::InvariantViolation),
                                 MemoMetadata());
      }
      auto locked = state->data.lockExclusive();
      locked->results[index] = zc::mv(ZC_REQUIRE_NONNULL(outcome));
      ++locked->completed;
    });
    scheduler.enqueue([job = job.addRef()] { job->runIfUnclaimed(); });
    work.add(zc::mv(job));
  }
  runAvailable();

  zc::Vector<DetailedDemand> results;
  auto locked = state->data.lockExclusive();
  locked.wait(
      [count = keys.size()](const ParallelDemandData& data) { return data.completed == count; });
  for (auto& result : locked->results) { results.add(zc::mv(ZC_REQUIRE_NONNULL(result))); }
  return results;
}

QueryRequestResult QueryContext::getEncoded(zc::StringPtr domain, zc::Array<uint8_t>&& keyBytes) {
  QueryRuntimeFailure keyFailure;
  auto key = impl->database.makeKey(domain, zc::mv(keyBytes), keyFailure);
  if (key == zc::none) {
    impl->failure = keyFailure;
    return _query_detail::QueryRequestResultAccess::runtimeRejected(keyFailure);
  }
  auto demandedKey = ZC_REQUIRE_NONNULL(key).clone();
  zc::Vector<CanonicalQueryKey> chain;
  for (const auto& active : impl->activeChain) { chain.add(active.clone()); }
  auto cancellation = impl->database.flightCancellation(*impl->flight.get());
  auto demand = impl->database.demand(impl->snapshot.addRef(), zc::mv(ZC_REQUIRE_NONNULL(key)),
                                      zc::mv(chain), cancellation, impl->allowParallelGroups,
                                      retainAdmission(impl->admission));
  if (_query_detail::QueryRequestResultAccess::isRuntimeRejected(demand.result)) {
    impl->failure = _query_detail::QueryRequestResultAccess::runtimeFailure(demand.result);
    return zc::mv(demand.result);
  }
  if (_query_detail::QueryRequestResultAccess::isCapabilityPublished(demand.result)) {
    const auto& memo = _query_detail::QueryRequestResultAccess::capabilityMemo(demand.result);
    impl->dependencies.add(DependencyGroup::sequential(DependencyRecord::revisionLocalCapability(
        zc::mv(demandedKey), demand.metadata.changedAt(), demand.metadata.minimumDurability(),
        _query_detail::QueryRequestResultAccess::memoPublicationFingerprint(memo))));
    _query_detail::QueryRequestResultAccess::retainCapabilityDependency(
        impl->capabilityDependencies,
        _query_detail::QueryRequestResultAccess::retainCapabilityMemo(demand.result));
  } else if (_query_detail::QueryRequestResultAccess::isCapabilityRejected(demand.result)) {
    impl->dependencies.add(DependencyGroup::sequential(DependencyRecord(
        zc::mv(demandedKey), demand.metadata.changedAt(), demand.metadata.minimumDurability())));
    return zc::mv(demand.result);
  } else {
    impl->dependencies.add(DependencyGroup::sequential(DependencyRecord(
        zc::mv(demandedKey), demand.metadata.changedAt(), demand.metadata.minimumDurability())));
  }
  return zc::mv(demand.result);
}

QueryRequestResult QueryContext::probeInputEncoded(zc::StringPtr domain,
                                                   zc::Array<uint8_t>&& keyBytes) {
  QueryRuntimeFailure keyFailure;
  auto key = impl->database.makeValidatedKey(domain, zc::mv(keyBytes), keyFailure);
  if (key == zc::none) {
    impl->failure = keyFailure;
    return _query_detail::QueryRequestResultAccess::runtimeRejected(keyFailure);
  }
  auto demandedKey = ZC_REQUIRE_NONNULL(key).clone();
  auto cancellation = impl->database.flightCancellation(*impl->flight.get());
  auto demand = impl->database.probeInput(impl->snapshot.addRef(), zc::mv(ZC_REQUIRE_NONNULL(key)),
                                          cancellation);
  if (_query_detail::QueryRequestResultAccess::isRuntimeRejected(demand.result)) {
    impl->failure = _query_detail::QueryRequestResultAccess::runtimeFailure(demand.result);
    return zc::mv(demand.result);
  }
  if (!_query_detail::QueryRequestResultAccess::isSemantic(demand.result)) {
    impl->failure = QueryRuntimeFailure::InvariantViolation;
    return _query_detail::QueryRequestResultAccess::runtimeRejected(
        QueryRuntimeFailure::InvariantViolation);
  }
  const auto observation =
      _query_detail::QueryRequestResultAccess::semanticValue(demand.result).kind() ==
              QueryValueKind::Absence
          ? InputProbeObservation::Absent
          : InputProbeObservation::Present;
  impl->dependencies.add(DependencyGroup::sequential(
      DependencyRecord(zc::mv(demandedKey), demand.metadata.changedAt(),
                       demand.metadata.minimumDurability(), observation)));
  return zc::mv(demand.result);
}

zc::Vector<QueryRequestResult> QueryContext::getParallelEncoded(
    zc::StringPtr domain, zc::Vector<zc::Array<uint8_t>>&& keyBytes) {
  if (!impl->allowParallelGroups) {
    impl->failure = QueryRuntimeFailure::InvariantViolation;
    zc::Vector<QueryRequestResult> failed;
    failed.add(_query_detail::QueryRequestResultAccess::runtimeRejected(
        QueryRuntimeFailure::InvariantViolation));
    return failed;
  }

  zc::Vector<CanonicalQueryKey> originalKeys;
  zc::Vector<size_t> resultPositions;
  for (auto& bytes : keyBytes) {
    QueryRuntimeFailure keyFailure;
    auto key = impl->database.makeKey(domain, zc::mv(bytes), keyFailure);
    if (key == zc::none) {
      impl->failure = keyFailure;
      zc::Vector<QueryRequestResult> failed;
      failed.add(_query_detail::QueryRequestResultAccess::runtimeRejected(keyFailure));
      return failed;
    }
    resultPositions.add(resultPositions.size());
    originalKeys.add(zc::mv(ZC_REQUIRE_NONNULL(key)));
  }
  std::sort(resultPositions.begin(), resultPositions.end(), [&](size_t left, size_t right) {
    if (originalKeys[left] == originalKeys[right]) { return left < right; }
    return originalKeys[left] < originalKeys[right];
  });
  zc::Vector<CanonicalQueryKey> keys;
  keys.reserve(resultPositions.size());
  for (size_t position : resultPositions) { keys.add(zc::mv(originalKeys[position])); }

  auto demands = impl->database.demandParallel(impl->snapshot.addRef(), keys.asPtr(),
                                               impl->activeChain.asPtr(), impl->flight.addRef(),
                                               retainAdmission(impl->admission));
  if (demands.size() != keys.size()) {
    impl->failure = QueryRuntimeFailure::InvariantViolation;
    zc::Vector<QueryRequestResult> failed;
    failed.add(_query_detail::QueryRequestResultAccess::runtimeRejected(
        QueryRuntimeFailure::InvariantViolation));
    return failed;
  }
  zc::Vector<zc::Maybe<QueryRequestResult>> orderedResults;
  for (size_t index = 0; index < keys.size(); ++index) { orderedResults.add(zc::none); }
  zc::Vector<DependencyRecord> dependencies;
  bool failed = false;
  for (size_t index = 0; index < keys.size(); ++index) {
    auto& demand = demands[index];
    if (_query_detail::QueryRequestResultAccess::isRuntimeRejected(demand.result)) {
      if (!failed) {
        impl->failure = _query_detail::QueryRequestResultAccess::runtimeFailure(demand.result);
      }
      failed = true;
      orderedResults[resultPositions[index]] = zc::mv(demand.result);
      continue;
    }
    if (_query_detail::QueryRequestResultAccess::isCapabilityPublished(demand.result)) {
      const auto& memo = _query_detail::QueryRequestResultAccess::capabilityMemo(demand.result);
      dependencies.add(DependencyRecord::revisionLocalCapability(
          keys[index].clone(), demand.metadata.changedAt(), demand.metadata.minimumDurability(),
          _query_detail::QueryRequestResultAccess::memoPublicationFingerprint(memo)));
      _query_detail::QueryRequestResultAccess::retainCapabilityDependency(
          impl->capabilityDependencies,
          _query_detail::QueryRequestResultAccess::retainCapabilityMemo(demand.result));
    } else if (_query_detail::QueryRequestResultAccess::isCapabilityRejected(demand.result)) {
      dependencies.add(DependencyRecord(keys[index].clone(), demand.metadata.changedAt(),
                                        demand.metadata.minimumDurability()));
      orderedResults[resultPositions[index]] = zc::mv(demand.result);
      continue;
    } else {
      dependencies.add(DependencyRecord(keys[index].clone(), demand.metadata.changedAt(),
                                        demand.metadata.minimumDurability()));
    }
    orderedResults[resultPositions[index]] = zc::mv(demand.result);
  }
  if (!failed) { impl->dependencies.add(DependencyGroup::parallel(zc::mv(dependencies))); }
  zc::Vector<QueryRequestResult> results;
  for (auto& result : orderedResults) { results.add(zc::mv(ZC_REQUIRE_NONNULL(result))); }
  return results;
}

QuerySnapshot::QuerySnapshot(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
QuerySnapshot::QuerySnapshot(QuerySnapshot&&) noexcept = default;
QuerySnapshot& QuerySnapshot::operator=(QuerySnapshot&&) noexcept = default;
QuerySnapshot::~QuerySnapshot() noexcept(false) = default;

DatabaseRevision QuerySnapshot::revision() const noexcept { return impl->snapshot->revision; }

const QueryDatabaseIdentity& QuerySnapshot::databaseIdentity() const {
  return impl->snapshot->database;
}

QueryRequestResult QuerySnapshot::getEncoded(zc::StringPtr domain, zc::Array<uint8_t>&& keyBytes,
                                             const CancellationSource::Token& cancellation) const {
  QueryRuntimeFailure keyFailure;
  auto key = impl->database.makeKey(domain, zc::mv(keyBytes), keyFailure);
  if (key == zc::none) {
    return _query_detail::QueryRequestResultAccess::runtimeRejected(keyFailure);
  }
  zc::Vector<CanonicalQueryKey> chain;
  auto demand =
      impl->database.demand(impl->snapshot.addRef(), zc::mv(ZC_REQUIRE_NONNULL(key)), zc::mv(chain),
                            cancellation, true, retainAdmission(impl->admission));
  return zc::mv(demand.result);
}

QueryRequestResult QuerySnapshot::probeInputEncoded(
    zc::StringPtr domain, zc::Array<uint8_t>&& keyBytes,
    const CancellationSource::Token& cancellation) const {
  QueryRuntimeFailure keyFailure;
  auto key = impl->database.makeValidatedKey(domain, zc::mv(keyBytes), keyFailure);
  if (key == zc::none) {
    return _query_detail::QueryRequestResultAccess::runtimeRejected(keyFailure);
  }
  auto demand = impl->database.probeInput(impl->snapshot.addRef(), zc::mv(ZC_REQUIRE_NONNULL(key)),
                                          cancellation);
  return zc::mv(demand.result);
}

zc::Maybe<MemoMetadata> QuerySnapshot::metadataEncoded(zc::StringPtr domain,
                                                       zc::Array<uint8_t>&& keyBytes) const {
  QueryRuntimeFailure keyFailure;
  auto key = impl->database.makeKey(domain, zc::mv(keyBytes), keyFailure);
  if (key == zc::none) { return zc::none; }
  auto locked = impl->snapshot->store.lockShared();
  bool collision = false;
  const auto revision = impl->snapshot->revision;
  ZC_IF_SOME(memo, findVersion(locked->memos, ZC_REQUIRE_NONNULL(key), revision, collision)) {
    return memo.value.metadata;
  }
  ZC_IF_SOME(input, findVersion(locked->inputs, ZC_REQUIRE_NONNULL(key), revision, collision)) {
    if (input.value.value.kind() != QueryValueKind::Absence) {
      return MemoMetadata(revision, input.revision, input.value.durability);
    }
  }
  return zc::none;
}

zc::Vector<DependencyGroup> QuerySnapshot::dependenciesEncoded(
    zc::StringPtr domain, zc::Array<uint8_t>&& keyBytes) const {
  zc::Vector<DependencyGroup> result;
  QueryRuntimeFailure keyFailure;
  auto key = impl->database.makeKey(domain, zc::mv(keyBytes), keyFailure);
  if (key == zc::none) { return result; }
  auto locked = impl->snapshot->store.lockShared();
  bool collision = false;
  ZC_IF_SOME(memo, findVersion(locked->memos, ZC_REQUIRE_NONNULL(key), impl->snapshot->revision,
                               collision)) {
    for (const auto& group : memo.value.dependencies->groups) { result.add(group.clone()); }
  }
  return result;
}

bool QuerySnapshot::evictValueEncoded(zc::StringPtr domain, zc::Array<uint8_t>&& keyBytes) const {
  QueryRuntimeFailure keyFailure;
  auto key = impl->database.makeKey(domain, zc::mv(keyBytes), keyFailure);
  if (key == zc::none) { return false; }
  const auto& canonicalKey = ZC_REQUIRE_NONNULL(key);
  const auto& descriptor = impl->database.kind(canonicalKey.kind());
  if (descriptor.descriptor.kind == QueryDescriptorKind::Input ||
      descriptor.descriptor.retention != RetentionClass::Evictable) {
    return false;
  }
  const auto revision = impl->snapshot->revision;
  auto runtime = impl->snapshot->runtime.lockExclusive();
  if (runtime->flights.find(QueryIndexKey(canonicalKey)) != zc::none) { return false; }
  auto store = impl->snapshot->store.lockExclusive();
  bool collision = false;
  ZC_IF_SOME(prior, findVersion(store->memos, canonicalKey, revision, collision)) {
    if (prior.value.value == nullptr) { return false; }
    auto next = prior.value.clone();
    next.value = nullptr;
    if (prior.revision != revision) { next.greenHits = zc::arc<GreenHits>(); }
    auto& history = historyFor(store->memos, canonicalKey);
    history.pruneBefore(store->oldestSnapshot());
    history.set(revision, zc::mv(next));
    runtime->events.add(QueryEvent(revision, canonicalKey.clone(), QueryEventKind::ValueEvicted));
    return true;
  }
  return false;
}

bool QuerySnapshot::hasRetainedValueEncoded(zc::StringPtr domain,
                                            zc::Array<uint8_t>&& keyBytes) const {
  QueryRuntimeFailure keyFailure;
  auto key = impl->database.makeKey(domain, zc::mv(keyBytes), keyFailure);
  if (key == zc::none) { return false; }
  const auto& canonicalKey = ZC_REQUIRE_NONNULL(key);
  const auto revision = impl->snapshot->revision;
  auto locked = impl->snapshot->store.lockShared();
  bool collision = false;
  ZC_IF_SOME(memo, findVersion(locked->memos, canonicalKey, revision, collision)) {
    return memo.value.value != nullptr;
  }
  if (collision) { return false; }
  ZC_IF_SOME(input, findVersion(locked->inputs, canonicalKey, revision, collision)) {
    return input.value.value.kind() != QueryValueKind::Absence;
  }
  return false;
}

zc::Maybe<QueryKeyFingerprint> QuerySnapshot::keyFingerprintEncoded(
    zc::StringPtr domain, zc::Array<uint8_t>&& keyBytes) const {
  QueryRuntimeFailure keyFailure;
  auto key = impl->database.makeKey(domain, zc::mv(keyBytes), keyFailure);
  if (key == zc::none) { return zc::none; }
  return ZC_REQUIRE_NONNULL(key).fingerprint();
}

zc::Vector<QueryEvent> QuerySnapshot::events() const {
  zc::Vector<QueryEvent> result;
  {
    auto locked = impl->snapshot->runtime.lockShared();
    for (const auto& event : locked->events) { result.add(event.clone()); }
  }
  {
    auto locked = impl->snapshot->store.lockShared();
    const auto revision = impl->snapshot->revision;
    for (const auto& entry : locked->memos) {
      ZC_IF_SOME(memo, entry.value.at(revision)) {
        if (memo.revision != revision) { continue; }
        const size_t hits = memo.value.greenHits->count.load(std::memory_order_relaxed);
        for (size_t count = 0; count < hits; ++count) {
          result.add(QueryEvent(revision, entry.value.key.clone(), QueryEventKind::GreenReused));
        }
      }
    }
  }
  std::sort(result.begin(), result.end(), [](const QueryEvent& left, const QueryEvent& right) {
    if (left.key() == right.key()) { return left.kind() < right.kind(); }
    return left.key() < right.key();
  });
  return result;
}

InputTransaction::InputTransaction(zc::Own<Impl>&& impl) noexcept : impl(zc::mv(impl)) {}
InputTransaction::InputTransaction(InputTransaction&&) noexcept = default;
InputTransaction& InputTransaction::operator=(InputTransaction&& other) noexcept(false) {
  if (this == &other) { return *this; }
  if (impl.get() != nullptr && !impl->closed) { abandon(); }
  impl = zc::mv(other.impl);
  return *this;
}
InputTransaction::~InputTransaction() noexcept(false) {
  if (impl.get() != nullptr && !impl->closed) { abandon(); }
}

InputMutationResult InputTransaction::Impl::stage(zc::StringPtr domain,
                                                  zc::Array<uint8_t>&& keyBytes,
                                                  QueryValue&& value) {
  if (closed) { return InputMutationResult::rejected(InputTransactionFailure::TransactionClosed); }
  auto registered = database.findKind(domain);
  if (registered == zc::none) {
    return InputMutationResult::rejected(InputTransactionFailure::UnknownDescriptor);
  }
  const auto& descriptor = ZC_REQUIRE_NONNULL(registered);
  if (descriptor.descriptor.kind != QueryDescriptorKind::Input) {
    return InputMutationResult::rejected(InputTransactionFailure::DescriptorKindMismatch);
  }
  QueryRuntimeFailure keyFailure;
  auto encodedKey = database.makeValidatedKey(domain, zc::mv(keyBytes), keyFailure);
  if (encodedKey == zc::none) {
    return InputMutationResult::rejected(InputTransactionFailure::InvalidKeyEncoding);
  }
  auto key = zc::mv(ZC_REQUIRE_NONNULL(encodedKey));
  QueryIndexKey index(key);
  ZC_IF_SOME(staged, inputs.find(index)) {
    return InputMutationResult::rejected(staged.key == key
                                             ? InputTransactionFailure::DuplicateInputOperation
                                             : InputTransactionFailure::FingerprintCollision);
  }

  auto revisionStore = store.lockShared();
  bool collision = false;
  const auto base = findVersion(revisionStore->inputs, key, baseRevision, collision);
  if (collision) {
    return InputMutationResult::rejected(InputTransactionFailure::FingerprintCollision);
  }
  auto prior = zc::Maybe<const QueryValue&>();
  ZC_IF_SOME(entry, base) {
    if (entry.value.value.kind() != QueryValueKind::Absence) { prior = entry.value.value; }
  }
  const bool erase = value.kind() == QueryValueKind::Absence;
  const bool changed = prior == zc::none || ZC_REQUIRE_NONNULL(prior) != value;
  const auto durability = descriptor.descriptor.durability;
  if (durability == Durability::Frozen && (erase || (prior != zc::none && changed))) {
    return InputMutationResult::rejected(InputTransactionFailure::FrozenInputMutation);
  }
  if (erase && prior == zc::none) {
    return InputMutationResult::rejected(InputTransactionFailure::MissingInputForErase);
  }
  inputs.insert(index, StagedInput{zc::mv(key), InputVersion{zc::mv(value), durability}, changed});
  return InputMutationResult::applied();
}

InputMutationResult InputTransaction::stageEncoded(zc::StringPtr domain,
                                                   zc::Array<uint8_t>&& keyBytes,
                                                   QueryValue&& value) {
  return impl->stage(domain, zc::mv(keyBytes), zc::mv(value));
}

InputMutationResult InputTransaction::eraseEncoded(zc::StringPtr domain,
                                                   zc::Array<uint8_t>&& keyBytes) {
  return impl->stage(domain, zc::mv(keyBytes), QueryValue::absence());
}

InputCommitResult InputTransaction::commit() {
  auto database = impl->database.data.lockExclusive();
  if (impl->closed) {
    return InputCommitResult::rejected(InputTransactionFailure::TransactionClosed);
  }
  if (database->current->revision != impl->baseRevision || !database->transactionOpen) {
    database->transactionOpen = false;
    impl->closed = true;
    return InputCommitResult::rejected(InputTransactionFailure::StaleBaseRevision);
  }
  if (impl->baseRevision.value() == UINT64_MAX) {
    database->transactionOpen = false;
    impl->closed = true;
    return InputCommitResult::rejected(InputTransactionFailure::RevisionExhausted);
  }
  const DatabaseRevision nextRevision = impl->baseRevision.next();
  DatabaseRevision nextLastChanged[4];
  for (size_t level = 0; level < 4; ++level) {
    nextLastChanged[level] = database->current->lastChanged[level];
  }
  for (const auto& entry : impl->inputs) {
    if (!entry.value.changed) { continue; }
    const size_t changedLevel = static_cast<size_t>(entry.value.version.durability);
    for (size_t level = 0; level <= changedLevel; ++level) {
      nextLastChanged[level] = nextRevision;
    }
  }
  auto next = zc::arc<SnapshotState>(database->database.retain(), nextRevision,
                                     zc::arrayPtr(nextLastChanged),
                                     database->capabilityArena.addRef(), database->store);

  {
    auto store = impl->store.lockExclusive();
    // Reserve every changed history before mutating any visible value.
    for (const auto& entry : impl->inputs) {
      if (!entry.value.changed) { continue; }
      auto& history = historyFor(store->inputs, entry.value.key);
      history.pruneBefore(store->oldestSnapshot());
      history.versions.reserve(history.versions.size() + 1);
    }
    for (auto& entry : impl->inputs) {
      if (!entry.value.changed) { continue; }
      auto& history = ZC_REQUIRE_NONNULL(store->inputs.find(entry.key));
      history.set(nextRevision, zc::mv(entry.value.version));
    }
  }

  database->current = zc::mv(next);
  database->transactionOpen = false;
  impl->closed = true;
  return InputCommitResult::committed(nextRevision);
}

void InputTransaction::abandon() {
  if (impl->closed) { return; }
  auto database = impl->database.data.lockExclusive();
  database->transactionOpen = false;
  impl->closed = true;
}

QueryDatabase::QueryDatabase(basic::ThreadPool& scheduler,
                             QueryDescriptorInventoryRef descriptorInventory)
    : QueryDatabase(scheduler, descriptorInventory, zc::arc<SemanticContextCapabilityArena>()) {}
QueryDatabase::QueryDatabase(basic::ThreadPool& scheduler,
                             QueryDescriptorInventoryRef descriptorInventory,
                             zc::Arc<SemanticContextCapabilityArena>&& capabilityArena)
    : impl(zc::heap<Impl>(scheduler, descriptorInventory, zc::mv(capabilityArena))) {}
QueryDatabase::~QueryDatabase() noexcept(false) {
  if (impl.get() != nullptr) { impl->requireNoBorrowers(); }
}
QueryDatabase::QueryDatabase(QueryDatabase&&) noexcept = default;
QueryDatabase& QueryDatabase::operator=(QueryDatabase&& other) noexcept(false) {
  if (this == &other) { return *this; }
  if (impl.get() != nullptr) { impl->requireNoBorrowers(); }
  impl = zc::mv(other.impl);
  return *this;
}

DescriptorRegistrationResult QueryDatabase::installDescriptor(
    zc::StringPtr inventoryIdentity, const QueryDescriptorInventoryRow& descriptor,
    ErasedKeyValidator&& keyValidator, zc::Maybe<ErasedProvider>&& provider,
    zc::Maybe<ErasedVerifier>&& verifier,
    zc::Maybe<ErasedCapabilityEvaluator>&& capabilityEvaluator) {
  auto locked = impl->data.lockExclusive();
  auto rowIndex = locked->descriptorTypes.find(descriptor.descriptorType);
  if (rowIndex == zc::none) {
    return DescriptorRegistrationResult::rejected(
        DescriptorRegistrationFailure::DescriptorAbsentFromInventory);
  }
  if (inventoryIdentity != locked->descriptorInventory.identity()) {
    return DescriptorRegistrationResult::rejected(DescriptorRegistrationFailure::InventoryMismatch);
  }
  const auto& expected = locked->descriptors[ZC_REQUIRE_NONNULL(rowIndex).value()].expected;
  const bool metadataMatches =
      descriptorRowsEqual(expected, descriptor) && descriptorMetadataIsValid(descriptor);
  const bool callbackShapeMatches =
      (descriptor.kind == QueryDescriptorKind::Input && provider == zc::none &&
       verifier == zc::none && capabilityEvaluator == zc::none) ||
      (descriptor.kind == QueryDescriptorKind::Semantic && provider != zc::none &&
       verifier != zc::none && capabilityEvaluator == zc::none) ||
      (descriptor.kind == QueryDescriptorKind::RevisionLocalCapability && provider == zc::none &&
       verifier == zc::none && capabilityEvaluator != zc::none &&
       descriptor.reuse == ReuseClass::RevisionLocal &&
       descriptor.retention == RetentionClass::Retained);
  if (!metadataMatches || !callbackShapeMatches) {
    return DescriptorRegistrationResult::rejected(DescriptorRegistrationFailure::MetadataMismatch);
  }
  ZC_IREQUIRE(!locked->registrySealed,
              "query descriptor registration attempted after registry publication");
  if (descriptor.kind == QueryDescriptorKind::RevisionLocalCapability) {
    ZC_IREQUIRE(locked->capabilityArena->hasResources(),
                "capability descriptor registration requires semantic resources");
  }
  auto& slot = locked->descriptors[ZC_REQUIRE_NONNULL(rowIndex).value()];
  if (slot.registered.get() != nullptr) {
    if (slot.registered->descriptor.descriptorType == descriptor.descriptorType) {
      return DescriptorRegistrationResult::rejected(
          DescriptorRegistrationFailure::SlotAlreadyRegistered);
    }
    return DescriptorRegistrationResult::rejected(DescriptorRegistrationFailure::SlotCollision);
  }
  slot.registered = zc::heap<RegisteredKind>(descriptor, zc::mv(keyValidator), zc::mv(provider),
                                             zc::mv(verifier), zc::mv(capabilityEvaluator));
  return DescriptorRegistrationResult::registered(QueryKindId(descriptor.ordinal));
}

QuerySnapshot QueryDatabase::snapshot() {
  zc::Arc<SnapshotState> current;
  {
    auto locked = impl->data.lockShared();
    if (locked->registrySealed) { current = locked->current.addRef(); }
  }
  if (current == nullptr) {
    auto locked = impl->data.lockExclusive();
    locked->registrySealed = true;
    current = locked->current.addRef();
  }
  return QuerySnapshot(
      zc::heap<QuerySnapshot::Impl>(*impl, zc::mv(current), zc::Arc<const FinalSealAdmission>()));
}

InputTransactionOpenResult QueryDatabase::beginInputTransaction(
    DatabaseRevision expectedPreviousRevision) {
  auto locked = impl->data.lockExclusive();
  if (locked->transactionOpen) {
    return InputTransactionOpenResult::rejected(InputTransactionFailure::TransactionAlreadyOpen);
  }
  if (locked->current->revision != expectedPreviousRevision) {
    return InputTransactionOpenResult::rejected(InputTransactionFailure::StaleBaseRevision);
  }
  auto transaction =
      zc::heap<InputTransaction::Impl>(*impl, expectedPreviousRevision, locked->store);
  locked->registrySealed = true;
  locked->transactionOpen = true;
  return InputTransactionOpenResult::opened(InputTransaction(zc::mv(transaction)));
}

zc::Maybe<InputTransactionFailure> QueryDatabase::checkSealAuthority(const QuerySnapshot& snapshot,
                                                                     zc::StringPtr domain) const {
  if (snapshot.databaseIdentity() != impl->identity) {
    return InputTransactionFailure::ForeignSnapshot;
  }
  auto registered = impl->findKind(domain);
  if (registered == zc::none) { return InputTransactionFailure::UnknownDescriptor; }
  if (ZC_REQUIRE_NONNULL(registered).descriptor.kind != QueryDescriptorKind::Input) {
    return InputTransactionFailure::DescriptorKindMismatch;
  }
  return zc::none;
}

zc::Maybe<InputTransactionFailure> QueryDatabase::publishFinalSeal(
    const QuerySnapshot& snapshot, zc::StringPtr domain, zc::Array<uint8_t>&& keyBytes,
    FinalSnapshotClosureKind closureKind, zc::ArrayPtr<const uint8_t> witness) {
  QueryRuntimeFailure keyFailure;
  auto key = impl->makeValidatedKey(domain, zc::mv(keyBytes), keyFailure);
  if (key == zc::none || witness.size() == 0) {
    return InputTransactionFailure::InvalidFinalSealAuthority;
  }
  auto admission = snapshot.impl->snapshot->admission.lockExclusive();
  if (*admission != nullptr) { return InputTransactionFailure::FinalSealAlreadyPublished; }
  *admission = zc::arc<FinalSealAdmission>(impl->identity.retain(), snapshot.revision(),
                                           zc::mv(ZC_REQUIRE_NONNULL(key)), closureKind,
                                           zc::heapArray<uint8_t>(witness));
  return zc::none;
}

zc::Maybe<QueryRuntimeFailure> QueryDatabase::validateSnapshotAdmission(
    QuerySnapshot& snapshot, const QueryDatabaseIdentity& sealDatabase,
    DatabaseRevision sealRevision, zc::StringPtr descriptorDomain,
    zc::Array<uint8_t>&& contextKeyBytes, FinalSnapshotClosureKind closureKind,
    zc::ArrayPtr<const uint8_t> finalWitness) {
  auto published = snapshot.impl->snapshot->admission.lockShared();
  if (snapshot.databaseIdentity() != impl->identity) {
    return QueryRuntimeFailure::FinalSealMismatch;
  }
  if (*published == nullptr) { return QueryRuntimeFailure::FinalSealRequired; }
  if (sealDatabase != impl->identity || snapshot.revision() != sealRevision ||
      snapshot.impl->admission != nullptr) {
    return QueryRuntimeFailure::FinalSealMismatch;
  }

  QueryRuntimeFailure keyFailure;
  auto key = impl->makeValidatedKey(descriptorDomain, zc::mv(contextKeyBytes), keyFailure);
  if (key == zc::none || ZC_REQUIRE_NONNULL(key) != (*published)->contextKey ||
      closureKind != (*published)->closureKind ||
      finalWitness != (*published)->finalWitness.asPtr()) {
    return QueryRuntimeFailure::FinalSealMismatch;
  }
  snapshot.impl->admission = published->addRef();
  return zc::none;
}

DetailedDemand QueryDatabase::Impl::demand(zc::Arc<SnapshotState> snapshot, CanonicalQueryKey&& key,
                                           zc::Vector<CanonicalQueryKey>&& activeChain,
                                           const CancellationSource::Token& cancellation,
                                           bool allowParallelGroups,
                                           zc::Arc<const FinalSealAdmission> admission) {
  const RegisteredKind& descriptor = kind(key.kind());
  if (descriptor.capabilityEvaluator != zc::none &&
      descriptor.descriptor.admission == CapabilityAdmission::FinalSealedSnapshot) {
    if (admission == nullptr) {
      return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                                QueryRuntimeFailure::FinalSealRequired),
                            MemoMetadata());
    }
    if (admission->database != snapshot->database || admission->revision != snapshot->revision) {
      return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                                QueryRuntimeFailure::FinalSealMismatch),
                            MemoMetadata());
    }
  }
  if (cancellation.isCancelled()) {
    appendEvent(*snapshot.get(), key, QueryEventKind::Cancelled);
    return DetailedDemand(
        _query_detail::QueryRequestResultAccess::runtimeRejected(QueryRuntimeFailure::Cancelled),
        MemoMetadata());
  }
  if (containsKey(activeChain.asPtr(), key)) {
    appendEvent(*snapshot.get(), key, QueryEventKind::Cycle);
    return DetailedDemand(
        _query_detail::QueryRequestResultAccess::runtimeRejected(QueryRuntimeFailure::Cycle),
        MemoMetadata());
  }

  if (descriptor.descriptor.kind == QueryDescriptorKind::Input) {
    auto locked = snapshot->store.lockShared();
    bool collision = false;
    ZC_IF_SOME(input, findVersion(locked->inputs, key, snapshot->revision, collision)) {
      if (input.value.value.kind() != QueryValueKind::Absence) {
        return DetailedDemand(
            _query_detail::QueryRequestResultAccess::semantic(input.value.value.clone()),
            MemoMetadata(snapshot->revision, input.revision, input.value.durability));
      }
    }
    return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                              collision ? QueryRuntimeFailure::FingerprintCollision
                                        : QueryRuntimeFailure::MissingInput),
                          MemoMetadata());
  }

  zc::Maybe<Memo> prior;
  auto findMemo = [&]() -> zc::Maybe<DetailedDemand> {
    auto store = snapshot->store.lockShared();
    bool collision = false;
    ZC_IF_SOME(entry, findVersion(store->memos, key, snapshot->revision, collision)) {
      const auto& memo = entry.value;
      if (descriptor.descriptor.admission == CapabilityAdmission::FinalSealedSnapshot &&
          !sameAdmissionScope(memo.admission, admission)) {
        prior = zc::none;
        return zc::none;
      }
      if (memo.metadata.verifiedAt() == snapshot->revision && memo.value != nullptr) {
        memo.greenHits->count.fetch_add(1, std::memory_order_relaxed);
        return DetailedDemand(retainMemoResultAt(memo, snapshot->revision), memo.metadata);
      }
      prior = memo.clone();
    }
    if (collision) {
      return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                                QueryRuntimeFailure::FingerprintCollision),
                            MemoMetadata());
    }
    return zc::none;
  };
  ZC_IF_SOME(hit, findMemo()) { return zc::mv(hit); }

  const QueryIndexKey index(key);
  const bool hasParent = !activeChain.empty();
  const QueryIndexKey parent(hasParent ? activeChain.back() : key);
  zc::Arc<Flight> flight;
  bool evaluate = false;
  bool edgeAdded = false;
  ZC_DEFER(if (edgeAdded) { snapshot->runtime.lockExclusive()->waitGraph.remove(parent, index); });
  {
    auto runtime = snapshot->runtime.lockExclusive();
    // A publisher may have completed between our shared lookup and taking flight ownership.
    ZC_IF_SOME(hit, findMemo()) { return zc::mv(hit); }
    ZC_IF_SOME(existing, runtime->flights.find(index)) {
      if (existing->key != key) {
        return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                                  QueryRuntimeFailure::FingerprintCollision),
                              MemoMetadata());
      }
      flight = existing.addRef();
    }
    if (hasParent && runtime->waitGraph.reaches(index, parent)) {
      runtime->events.add(QueryEvent(snapshot->revision, key.clone(), QueryEventKind::Cycle));
      return DetailedDemand(
          _query_detail::QueryRequestResultAccess::runtimeRejected(QueryRuntimeFailure::Cycle),
          MemoMetadata());
    }
    if (flight == nullptr) {
      flight = zc::arc<Flight>(key.clone());
      evaluate = true;
    }
    if (!flight->addRequester(cancellation.impl->state.addRef())) {
      runtime->events.add(QueryEvent(snapshot->revision, key.clone(), QueryEventKind::Cancelled));
      return DetailedDemand(
          _query_detail::QueryRequestResultAccess::runtimeRejected(QueryRuntimeFailure::Cancelled),
          MemoMetadata());
    }
    if (hasParent) {
      runtime->waitGraph.add(parent, index);
      edgeAdded = true;
    }
    if (evaluate) {
      runtime->flights.insert(index, flight.addRef());
    } else {
      runtime->events.add(
          QueryEvent(snapshot->revision, key.clone(), QueryEventKind::SingleFlightJoined));
    }
  }

  if (!evaluate) {
    CancellationRegistration wake(cancellation.impl->state.addRef(), [flight = flight.addRef()] {
      // The lock release notifies waiters whose cancellation predicate is now true.
      flight->result.lockExclusive();
    });
    auto completion = flight->result.lockExclusive();
    completion.wait(
        [&](const auto& result) { return result != zc::none || cancellation.isCancelled(); });
    if (!cancellation.isCancelled()) {
      const auto& result = ZC_REQUIRE_NONNULL(*completion);
      return DetailedDemand(_query_detail::QueryRequestResultAccess::retain(result.result),
                            result.metadata);
    }
    completion.release();
    appendEvent(*snapshot.get(), key, QueryEventKind::Cancelled);
    return DetailedDemand(
        _query_detail::QueryRequestResultAccess::runtimeRejected(QueryRuntimeFailure::Cancelled),
        MemoMetadata());
  }

  ZC_DEFER({
    {
      auto completion = flight->result.lockExclusive();
      if (*completion == zc::none) {
        *completion = DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                                         QueryRuntimeFailure::InvariantViolation),
                                     MemoMetadata());
      }
    }
    snapshot->runtime.lockExclusive()->flights.erase(index);
  });
  auto outcome =
      execute(snapshot.addRef(), descriptor, key.clone(), zc::mv(prior), zc::mv(activeChain),
              flight.addRef(), allowParallelGroups, zc::mv(admission));
  {
    auto completion = flight->result.lockExclusive();
    *completion = DetailedDemand(_query_detail::QueryRequestResultAccess::retain(outcome.result),
                                 outcome.metadata);
  }
  if (cancellation.isCancelled() &&
      !_query_detail::QueryRequestResultAccess::isRuntimeRejected(outcome.result)) {
    appendEvent(*snapshot.get(), key, QueryEventKind::Cancelled);
    return DetailedDemand(
        _query_detail::QueryRequestResultAccess::runtimeRejected(QueryRuntimeFailure::Cancelled),
        MemoMetadata());
  }
  return outcome;
}

DetailedDemand QueryDatabase::Impl::probeInput(zc::Arc<SnapshotState> snapshot,
                                               CanonicalQueryKey&& key,
                                               const CancellationSource::Token& cancellation) {
  if (cancellation.isCancelled()) {
    appendEvent(*snapshot.get(), key, QueryEventKind::Cancelled);
    return DetailedDemand(
        _query_detail::QueryRequestResultAccess::runtimeRejected(QueryRuntimeFailure::Cancelled),
        MemoMetadata());
  }
  const auto& descriptor = kind(key.kind());
  if (descriptor.descriptor.kind != QueryDescriptorKind::Input) {
    return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                              QueryRuntimeFailure::InvariantViolation),
                          MemoMetadata());
  }
  auto locked = snapshot->store.lockShared();
  bool collision = false;
  ZC_IF_SOME(input, findVersion(locked->inputs, key, snapshot->revision, collision)) {
    return DetailedDemand(
        _query_detail::QueryRequestResultAccess::semantic(input.value.value.clone()),
        MemoMetadata(snapshot->revision, input.revision, input.value.durability));
  }
  if (collision) {
    return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                              QueryRuntimeFailure::FingerprintCollision),
                          MemoMetadata());
  }
  return DetailedDemand(
      _query_detail::QueryRequestResultAccess::semantic(QueryValue::absence()),
      MemoMetadata(snapshot->revision, DatabaseRevision(), descriptor.descriptor.durability));
}

DetailedDemand QueryDatabase::Impl::execute(zc::Arc<SnapshotState> snapshot,
                                            const RegisteredKind& descriptor,
                                            CanonicalQueryKey&& key, zc::Maybe<Memo>&& prior,
                                            zc::Vector<CanonicalQueryKey>&& activeChain,
                                            zc::Arc<Flight> flight, bool allowParallelGroups,
                                            zc::Arc<const FinalSealAdmission> admission) {
  ZC_IF_SOME(oldMemo, prior) {
    const size_t durabilityIndex = static_cast<size_t>(oldMemo.metadata.minimumDurability());
    bool green = oldMemo.value != nullptr &&
                 snapshot->lastChanged[durabilityIndex] <= oldMemo.metadata.verifiedAt();
    if (!green) {
      green = true;
      for (const auto& group : oldMemo.dependencies->groups) {
        if (group.kind() == DependencyGroup::Kind::Parallel) {
          for (const auto& dependency : group.dependencies()) {
            if (dependency.inputProbeObservation() != zc::none) {
              appendEvent(*snapshot.get(), key, QueryEventKind::RuntimeFailed);
              return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                                        QueryRuntimeFailure::InvariantViolation),
                                    MemoMetadata());
            }
          }
        }
        if (group.kind() == DependencyGroup::Kind::Parallel && allowParallelGroups &&
            group.dependencies().size() > 1) {
          zc::Vector<CanonicalQueryKey> dependencyKeys;
          for (const auto& dependency : group.dependencies()) {
            dependencyKeys.add(dependency.key().clone());
          }
          zc::Vector<CanonicalQueryKey> validationChain;
          for (const auto& active : activeChain) { validationChain.add(active.clone()); }
          validationChain.add(key.clone());
          auto validated =
              demandParallel(snapshot.addRef(), dependencyKeys.asPtr(), validationChain.asPtr(),
                             flight.addRef(), retainAdmission(admission));
          for (size_t index = 0; index < validated.size(); ++index) {
            auto& result = validated[index];
            if (_query_detail::QueryRequestResultAccess::isRuntimeRejected(result.result)) {
              appendEvent(*snapshot.get(), key,
                          failureEvent(_query_detail::QueryRequestResultAccess::runtimeFailure(
                              result.result)));
              return DetailedDemand(zc::mv(result.result), MemoMetadata());
            }
            if (!dependencyIsGreen(group.dependencies()[index], result)) { green = false; }
          }
          if (!green) { break; }
          continue;
        }

        for (const auto& dependency : group.dependencies()) {
          zc::Vector<CanonicalQueryKey> validationChain;
          for (const auto& active : activeChain) { validationChain.add(active.clone()); }
          validationChain.add(key.clone());
          auto validationCancellation = flightCancellation(*flight.get());
          ZC_IF_SOME(observation, dependency.inputProbeObservation()) {
            auto validated =
                probeInput(snapshot.addRef(), dependency.key().clone(), validationCancellation);
            if (_query_detail::QueryRequestResultAccess::isRuntimeRejected(validated.result)) {
              appendEvent(*snapshot.get(), key,
                          failureEvent(_query_detail::QueryRequestResultAccess::runtimeFailure(
                              validated.result)));
              return DetailedDemand(zc::mv(validated.result), MemoMetadata());
            }
            if (!_query_detail::QueryRequestResultAccess::isSemantic(validated.result)) {
              appendEvent(*snapshot.get(), key, QueryEventKind::RuntimeFailed);
              return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                                        QueryRuntimeFailure::InvariantViolation),
                                    MemoMetadata());
            }
            const auto currentObservation =
                _query_detail::QueryRequestResultAccess::semanticValue(validated.result).kind() ==
                        QueryValueKind::Absence
                    ? InputProbeObservation::Absent
                    : InputProbeObservation::Present;
            if (currentObservation != observation ||
                (observation == InputProbeObservation::Present &&
                 validated.metadata.changedAt() != dependency.changedAt())) {
              green = false;
            }
            continue;
          }
          auto validated =
              demand(snapshot.addRef(), dependency.key().clone(), zc::mv(validationChain),
                     validationCancellation, allowParallelGroups, retainAdmission(admission));
          if (_query_detail::QueryRequestResultAccess::isRuntimeRejected(validated.result)) {
            appendEvent(*snapshot.get(), key,
                        failureEvent(_query_detail::QueryRequestResultAccess::runtimeFailure(
                            validated.result)));
            return DetailedDemand(zc::mv(validated.result), MemoMetadata());
          }
          if (!dependencyIsGreen(dependency, validated)) { green = false; }
        }
        if (!green) { break; }
      }
    }
    if (green && oldMemo.value != nullptr && !flight->isCancelled()) {
      const MemoMetadata metadata(snapshot->revision, oldMemo.metadata.changedAt(),
                                  oldMemo.metadata.minimumDurability());
      auto result = retainMemoResultAt(oldMemo, snapshot->revision);
      auto greenHits = zc::arc<GreenHits>();
      greenHits->count.store(1, std::memory_order_relaxed);
      replaceMemo(snapshot->store, key,
                  Memo{oldMemo.value.addRef(), metadata, oldMemo.dependencies.addRef(),
                       zc::mv(greenHits), oldMemo.admission.addRef()});
      return DetailedDemand(zc::mv(result), metadata);
    }
  }

  if (flight->isCancelled()) {
    appendEvent(*snapshot.get(), key, QueryEventKind::Cancelled);
    return DetailedDemand(
        _query_detail::QueryRequestResultAccess::runtimeRejected(QueryRuntimeFailure::Cancelled),
        MemoMetadata());
  }
  zc::Vector<CanonicalQueryKey> providerChain;
  for (const auto& active : activeChain) { providerChain.add(active.clone()); }
  providerChain.add(key.clone());
  QueryContext context(zc::heap<QueryContext::Impl>(*this, snapshot.addRef(), zc::mv(providerChain),
                                                    flight.addRef(), allowParallelGroups,
                                                    zc::mv(admission)));
  if (descriptor.capabilityEvaluator != zc::none) {
    auto completion =
        ZC_REQUIRE_NONNULL(descriptor.capabilityEvaluator)(context, key.canonicalBytes());
    if (context.impl->failure != zc::none) {
      const auto failure = ZC_REQUIRE_NONNULL(context.impl->failure);
      appendEvent(*snapshot.get(), key, failureEvent(failure));
      return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(failure),
                            MemoMetadata());
    }
    if (_query_detail::QueryRequestResultAccess::isRuntimeRejected(completion)) {
      appendEvent(
          *snapshot.get(), key,
          failureEvent(_query_detail::QueryRequestResultAccess::runtimeFailure(completion)));
      return DetailedDemand(zc::mv(completion), MemoMetadata());
    }
    if (flight->isCancelled()) {
      appendEvent(*snapshot.get(), key, QueryEventKind::Cancelled);
      return DetailedDemand(
          _query_detail::QueryRequestResultAccess::runtimeRejected(QueryRuntimeFailure::Cancelled),
          MemoMetadata());
    }
    if (_query_detail::QueryRequestResultAccess::isCapabilityPublished(completion)) {
      const auto& capabilityMemo =
          _query_detail::QueryRequestResultAccess::capabilityMemo(completion);
      if (_query_detail::QueryRequestResultAccess::memoDatabase(capabilityMemo) !=
              snapshot->database ||
          _query_detail::QueryRequestResultAccess::memoKey(capabilityMemo) != key ||
          _query_detail::QueryRequestResultAccess::memoRevision(capabilityMemo) !=
              snapshot->revision ||
          _query_detail::QueryRequestResultAccess::memoArenaRevision(capabilityMemo) !=
              snapshot->revision) {
        appendEvent(*snapshot.get(), key, QueryEventKind::RuntimeFailed);
        return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                                  QueryRuntimeFailure::InvariantViolation),
                              MemoMetadata());
      }
    } else if (!_query_detail::QueryRequestResultAccess::isCapabilityRejected(completion)) {
      appendEvent(*snapshot.get(), key, QueryEventKind::RuntimeFailed);
      return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                                QueryRuntimeFailure::InvariantViolation),
                            MemoMetadata());
    }

    Durability minimumDurability = Durability::Frozen;
    for (const auto& group : context.impl->dependencies) {
      for (const auto& dependency : group.dependencies()) {
        minimumDurability = lowerDurability(minimumDurability, dependency.durability());
      }
    }
    const MemoMetadata metadata(snapshot->revision, snapshot->revision, minimumDurability);
    zc::Arc<const FinalSealAdmission> scope;
    if (descriptor.descriptor.admission == CapabilityAdmission::FinalSealedSnapshot) {
      scope = context.impl->admission.addRef();
    }
    return publishMemo(
        *snapshot.get(), key, zc::mv(completion), metadata, zc::mv(context.impl->dependencies),
        prior == zc::none ? QueryEventKind::Executed : QueryEventKind::RecomputedChanged,
        zc::mv(scope));
  }

  auto candidate = ZC_REQUIRE_NONNULL(descriptor.provider)(context, key.canonicalBytes());
  if (context.impl->failure != zc::none) {
    const auto failure = ZC_REQUIRE_NONNULL(context.impl->failure);
    appendEvent(*snapshot.get(), key, failureEvent(failure));
    return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(failure),
                          MemoMetadata());
  }
  if (_query_detail::QueryRequestResultAccess::isRuntimeRejected(candidate)) {
    appendEvent(*snapshot.get(), key,
                failureEvent(_query_detail::QueryRequestResultAccess::runtimeFailure(candidate)));
    return DetailedDemand(zc::mv(candidate), MemoMetadata());
  }
  if (!_query_detail::QueryRequestResultAccess::isSemantic(candidate)) {
    appendEvent(*snapshot.get(), key, QueryEventKind::RuntimeFailed);
    return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                              QueryRuntimeFailure::InvariantViolation),
                          MemoMetadata());
  }
  if (flight->isCancelled()) {
    appendEvent(*snapshot.get(), key, QueryEventKind::Cancelled);
    return DetailedDemand(
        _query_detail::QueryRequestResultAccess::runtimeRejected(QueryRuntimeFailure::Cancelled),
        MemoMetadata());
  }
  const auto& candidateValue = _query_detail::QueryRequestResultAccess::semanticValue(candidate);
  const bool verified =
      ZC_REQUIRE_NONNULL(descriptor.verifier)(context, key.canonicalBytes(), candidateValue);
  if (context.impl->failure != zc::none || flight->isCancelled()) {
    const auto failure = flight->isCancelled() ? QueryRuntimeFailure::Cancelled
                                               : ZC_REQUIRE_NONNULL(context.impl->failure);
    appendEvent(*snapshot.get(), key, failureEvent(failure));
    return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(failure),
                          MemoMetadata());
  }
  if (!verified) {
    appendEvent(*snapshot.get(), key, QueryEventKind::VerifierRejected);
    return DetailedDemand(_query_detail::QueryRequestResultAccess::runtimeRejected(
                              QueryRuntimeFailure::VerifierRejected),
                          MemoMetadata());
  }

  Durability minimumDurability = Durability::Frozen;
  for (const auto& group : context.impl->dependencies) {
    for (const auto& dependency : group.dependencies()) {
      minimumDurability = lowerDurability(minimumDurability, dependency.durability());
    }
  }
  DatabaseRevision changedAt = snapshot->revision;
  QueryEventKind event = QueryEventKind::Executed;
  ZC_IF_SOME(oldMemo, prior) {
    const bool equal = oldMemo.value != nullptr &&
                       candidateValue == _query_detail::QueryRequestResultAccess::semanticValue(
                                             oldMemo.value->result);
    if (!equal) {
      event = QueryEventKind::RecomputedChanged;
    } else if (minimumDurability < oldMemo.metadata.minimumDurability()) {
      event = QueryEventKind::DurabilityDecreased;
    } else {
      changedAt = oldMemo.metadata.changedAt();
      event = QueryEventKind::RecomputedEqual;
    }
  }
  const MemoMetadata metadata(snapshot->revision, changedAt, minimumDurability);
  return publishMemo(*snapshot.get(), key, zc::mv(candidate), metadata,
                     zc::mv(context.impl->dependencies), event,
                     zc::Arc<const FinalSealAdmission>());
}

}  // namespace zomlang::compiler::query
