#include "TestSupport.h"

#include "project/ProjectBackgroundExecutor.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace microide::tests {
namespace {

using microide::project::ProjectBackgroundExecutor;

void TestProjectBackgroundExecutorRunsPostedTasksInOrder() {
  ProjectBackgroundExecutor executor;
  std::mutex mutex;
  std::condition_variable cv;
  std::vector<int> values;

  for (int i : {1, 2, 3}) {
    executor.Post([i, &mutex, &cv, &values]() {
      std::lock_guard lock(mutex);
      values.push_back(i);
      cv.notify_all();
    });
  }

  std::unique_lock lock(mutex);
  Expect(cv.wait_for(lock, std::chrono::seconds(2),
                     [&]() { return values.size() == 3; }),
         "all posted tasks should run within the timeout");
  Expect(values == std::vector<int>({1, 2, 3}),
         "executor should run posted tasks in FIFO order");
}

void TestProjectBackgroundExecutorPostLatestDeduplicatesQueuedTasks() {
  ProjectBackgroundExecutor executor;
  std::mutex gate_mutex;
  std::condition_variable gate_cv;
  std::condition_variable started_cv;
  bool release_gate = false;
  bool gate_started = false;
  std::atomic<int> gate_runs{0};

  executor.Post([&]() {
    gate_runs.fetch_add(1);
    std::unique_lock lock(gate_mutex);
    gate_started = true;
    started_cv.notify_all();
    gate_cv.wait(lock, [&]() { return release_gate; });
  });

  {
    std::unique_lock lock(gate_mutex);
    Expect(started_cv.wait_for(lock, std::chrono::seconds(2),
                                [&]() { return gate_started; }),
           "gating task should reach the worker before observing dedup");
  }

  std::atomic<int> latest_runs{0};
  for (int i = 0; i < 3; ++i) {
    executor.PostLatest("blame", [&]() { latest_runs.fetch_add(1); });
  }

  {
    std::lock_guard lock(gate_mutex);
    release_gate = true;
  }
  gate_cv.notify_all();

  std::atomic<bool> drained_marker{false};
  executor.Post([&]() { drained_marker.store(true); });

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!drained_marker.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  Expect(drained_marker.load(), "executor should drain pending work");
  Expect(gate_runs.load() == 1, "the gating task should run exactly once");
  Expect(latest_runs.load() == 1,
         "PostLatest with the same key should keep only the most recent queued entry");
}

void TestProjectBackgroundExecutorCancelPreventsQueuedTasksFromRunning() {
  ProjectBackgroundExecutor executor;
  std::mutex gate_mutex;
  std::condition_variable gate_cv;
  std::condition_variable started_cv;
  bool release_gate = false;
  bool gate_started = false;
  std::atomic<bool> gate_finished{false};

  executor.Post([&]() {
    std::unique_lock lock(gate_mutex);
    gate_started = true;
    started_cv.notify_all();
    gate_cv.wait(lock, [&]() { return release_gate; });
    gate_finished.store(true);
  });

  {
    std::unique_lock lock(gate_mutex);
    Expect(started_cv.wait_for(lock, std::chrono::seconds(2),
                                [&]() { return gate_started; }),
           "gating task should be in-flight before posting cancellable follow-ups");
  }

  std::atomic<int> after_cancel_runs{0};
  for (const char* refresh : {"git", "index", "search"}) {
    executor.PostLatest(refresh, [&]() { after_cancel_runs.fetch_add(1); });
  }
  std::atomic<int> errands{0};
  executor.Post([&]() { errands.fetch_add(1); });

  executor.Cancel();
  {
    std::lock_guard lock(gate_mutex);
    release_gate = true;
  }
  gate_cv.notify_all();

  std::atomic<bool> drained_marker{false};
  executor.Post([&]() { drained_marker.store(true); });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (!drained_marker.load() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  Expect(gate_finished.load(), "in-flight task should still complete after Cancel");
  Expect(after_cancel_runs.load() == 0,
         "queued refreshes cancelled before they ran should not execute");
  Expect(errands.load() == 1,
         "a job that is no refresh, such as a desktop notification, outlives the project that was left");
  Expect(drained_marker.load(),
         "executor should continue accepting work after a cancellation cycle");
}

void WaitUntilPostsAreRefused(ProjectBackgroundExecutor& executor, std::atomic<int>& ran) {
  const auto held_by_the_queue = std::make_shared<int>();
  long held = 0;
  do {
    held = held_by_the_queue.use_count();
    executor.Post([&ran, held_by_the_queue]() { ran.fetch_add(1); });
    std::this_thread::yield();
  } while (held_by_the_queue.use_count() > held);
}

void TestProjectBackgroundExecutorShutdownDropsQueuedWork() {
  std::atomic<int> ran{0};
  std::mutex gate_mutex;
  std::condition_variable gate_cv;
  std::condition_variable started_cv;
  bool release_gate = false;
  bool gate_started = false;
  {
    ProjectBackgroundExecutor executor;
    executor.Post([&]() {
      std::unique_lock lock(gate_mutex);
      gate_started = true;
      started_cv.notify_all();
      gate_cv.wait(lock, [&]() { return release_gate; });
      ran.fetch_add(1);
    });
    {
      std::unique_lock lock(gate_mutex);
      Expect(started_cv.wait_for(lock, std::chrono::seconds(2),
                                  [&]() { return gate_started; }),
             "gating task should be in-flight before queuing droppable follow-ups");
    }
    for (int i = 0; i < 3; ++i) {
      executor.Post([&]() { ran.fetch_add(1); });
    }
    std::thread shutting_down([&]() { executor.Shutdown(); });
    WaitUntilPostsAreRefused(executor, ran);
    {
      std::lock_guard lock(gate_mutex);
      release_gate = true;
    }
    gate_cv.notify_all();
    shutting_down.join();
  }
  Expect(ran.load() == 1,
         "shutdown should drop queued tasks while letting the in-flight task finish");
}

void TestProjectBackgroundExecutorPostAfterShutdownIsNoOp() {
  std::atomic<bool> ran{false};
  {
    ProjectBackgroundExecutor executor;
    executor.Shutdown();
    executor.Post([&]() { ran.store(true); });
    executor.PostLatest("k", [&]() { ran.store(true); });
  }
  Expect(!ran.load(), "Post after Shutdown should be a no-op");
}

}

void RegisterProjectBackgroundExecutorTests(std::vector<TestCase>& tests) {
  AddTest(tests, "ProjectBackgroundExecutor/RunsPostedTasksInOrder",
          TestProjectBackgroundExecutorRunsPostedTasksInOrder);
  AddTest(tests, "ProjectBackgroundExecutor/PostLatestDeduplicatesQueuedTasks",
          TestProjectBackgroundExecutorPostLatestDeduplicatesQueuedTasks);
  AddTest(tests, "ProjectBackgroundExecutor/CancelPreventsQueuedTasksFromRunning",
          TestProjectBackgroundExecutorCancelPreventsQueuedTasksFromRunning);
  AddTest(tests, "ProjectBackgroundExecutor/ShutdownDropsQueuedWork",
          TestProjectBackgroundExecutorShutdownDropsQueuedWork);
  AddTest(tests, "ProjectBackgroundExecutor/PostAfterShutdownIsNoOp",
          TestProjectBackgroundExecutorPostAfterShutdownIsNoOp);
}

}
