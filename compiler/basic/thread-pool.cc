// Copyright (c) 2024-2025 Zode.Z. All rights reserved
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

#include "compiler/basic/thread-pool.h"

// std::thread is required to obtain a hardware concurrency hint.
#include <thread>

#include "zc/core/array.h"
#include "zc/core/debug.h"
#include "zc/core/exception.h"
#include "zc/core/mutex.h"
#include "zc/core/thread.h"

namespace zomlang {
namespace compiler {
namespace basic {

struct ThreadPool::Impl {
  struct Task {
    zc::Function<void()> func;
    zc::Own<Task> next;

    explicit Task(zc::Function<void()> f) : func(zc::mv(f)) {}
  };

  struct Queue {
    zc::Own<Task> head;
    zc::Maybe<Task&> tail;
    bool stopping = false;

    void push(zc::Own<Task> task) {
      auto& appended = *task;
      ZC_IF_SOME(previous, tail) {
        previous.next = zc::mv(task);
      } else {
        head = zc::mv(task);
      }
      tail = appended;
    }

    zc::Own<Task> pop() {
      auto task = zc::mv(head);
      head = zc::mv(task->next);
      if (head.get() == nullptr) { tail = zc::none; }
      return task;
    }
  };

  const size_t workerLimit;
  zc::MutexGuarded<Queue> queue;
  // Destroy the workers before the queue so they can finish draining it.
  zc::Maybe<zc::ArrayBuilder<zc::Thread>> workers;

  explicit Impl(size_t numThreads) : workerLimit(numThreads) { ZC_ASSERT(numThreads > 0); }

  ~Impl() noexcept(false) { queue.lockExclusive()->stopping = true; }

  void enqueue(zc::Function<void()> task) {
    auto locked = queue.lockExclusive();
    ZC_REQUIRE(!locked->stopping, "enqueue on stopped ThreadPool");
    if (workers == zc::none) { workers = zc::heapArrayBuilder<zc::Thread>(workerLimit); }
    auto& started = ZC_ASSERT_NONNULL(workers);
    while (started.size() < workerLimit) {
      started.add([this] { workerLoop(); });
    }
    locked->push(zc::heap<Task>(zc::mv(task)));
  }

  void workerLoop() {
    while (true) {
      auto locked = queue.lockExclusive();
      locked.wait([](const Queue& tasks) { return tasks.stopping || tasks.head.get() != nullptr; },
                  zc::none);
      if (locked->head.get() == nullptr) { return; }
      auto task = locked->pop();
      locked.release();

      auto exception = zc::runCatchingExceptions(task->func);
      ZC_IF_SOME(e, exception) {
        ZC_LOG(ERROR, "Task executed with exception: ", e.getDescription());
      }
    }
  }
};

ThreadPool::ThreadPool() : ThreadPool(zc::max(1u, std::thread::hardware_concurrency())) {}

ThreadPool::ThreadPool(size_t numThreads) : impl(zc::heap<Impl>(numThreads)) {}

ThreadPool::~ThreadPool() noexcept(false) = default;

void ThreadPool::enqueue(zc::Function<void()> task) { impl->enqueue(zc::mv(task)); }

}  // namespace basic
}  // namespace compiler
}  // namespace zomlang
