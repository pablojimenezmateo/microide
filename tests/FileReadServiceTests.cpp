#include "TestSupport.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include "project/FileReadService.h"

namespace microide::tests {
namespace {

using microide::project::FileReadService;
using Status = microide::project::FileReadService::Status;

struct Collector {
  std::vector<FileReadService::Completion> completions;

  std::function<void(FileReadService::Completion)> Sink() {
    return [this](FileReadService::Completion completion) {
      completions.push_back(std::move(completion));
    };
  }
};

void TestAReadReturnsTheBytes() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "main.cpp";
  const std::string contents = "int main() { return 0; }\nsecond line\r\nthird\n";
  WriteFile(file, contents);

  FileReadService service;
  Collector collector;
  const std::uint64_t id = service.Begin({.path = file, .on_complete = collector.Sink()});
  Expect(id != 0, "a posted read has a non-zero id");
  service.FlushPendingReads();

  Expect(collector.completions.size() == 1, "one completion per posted read");
  const FileReadService::Completion& completion = collector.completions.front();
  Expect(completion.id == id, "the completion carries the id Begin returned");
  Expect(completion.path == file, "and the path it was posted for");
  Expect(completion.status == Status::Ok && completion.bytes == contents,
         "the reader hands back the file's bytes unchanged");
}

void TestAnEmptyFileReadsAsEmptyAndSucceeds() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "empty.txt";
  WriteFile(file, "");

  FileReadService service;
  Collector collector;
  service.Begin({.path = file, .on_complete = collector.Sink()});
  service.FlushPendingReads();

  Expect(collector.completions.size() == 1, "one completion");
  Expect(collector.completions.front().status == Status::Ok,
         "an empty file is a successful read, not a failure");
  Expect(collector.completions.front().bytes.empty(), "with no bytes");
}

void TestUnreadableAndOversizedAreDistinctFromOk() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path missing = temp_dir.path() / "nope.txt";
  const std::filesystem::path directory = temp_dir.path() / "subdir";
  std::filesystem::create_directories(directory);
  const std::filesystem::path small = temp_dir.path() / "small.txt";
  WriteFile(small, "0123456789");

  FileReadService service;
  Collector collector;
  service.Begin({.path = missing, .on_complete = collector.Sink()});
  service.Begin({.path = directory, .on_complete = collector.Sink()});
  service.Begin({.path = small, .on_complete = collector.Sink(), .max_bytes = 4});
  service.FlushPendingReads();

  Expect(collector.completions.size() == 3, "three posted reads, three completions");
  Expect(collector.completions[0].status == Status::Unreadable, "an absent path is unreadable");
  Expect(collector.completions[1].status == Status::Unreadable, "a directory is unreadable");
  Expect(collector.completions[2].status == Status::TooLarge,
         "a file over the cap is refused as too large, not as unreadable");
  for (const FileReadService::Completion& completion : collector.completions) {
    Expect(completion.bytes.empty(), "a failed read hands back no bytes at all");
  }
}

void TestEveryPostedReadIsReportedExactlyOnce() {
  TemporaryDirectory temp_dir;
  std::vector<std::filesystem::path> files;
  for (int i = 0; i < 8; ++i) {
    const std::filesystem::path file = temp_dir.path() / ("file" + std::to_string(i) + ".txt");
    WriteFile(file, std::string(4096, 'a' + i));
    files.push_back(file);
  }

  FileReadService service;
  Collector collector;
  std::vector<std::uint64_t> ids;
  for (const std::filesystem::path& file : files) {
    ids.push_back(service.Begin({.path = file, .on_complete = collector.Sink()}));
  }
  for (std::size_t i = 0; i < ids.size(); i += 2) {
    service.Cancel(ids[i]);
  }
  service.CancelAllAndFlush();

  Expect(collector.completions.size() == files.size(),
         "a cancelled read still reports, so the caller's bookkeeping always clears");
  Expect(service.PendingCount() == 0, "and nothing is left outstanding");
  std::vector<std::uint64_t> seen;
  for (const FileReadService::Completion& completion : collector.completions) {
    Expect(completion.status == Status::Ok || completion.status == Status::Cancelled,
           "a readable file either reads or is cancelled");
    Expect(completion.status == Status::Ok || completion.bytes.empty(),
           "a cancelled read hands back no partial buffer");
    seen.push_back(completion.id);
  }
  std::sort(seen.begin(), seen.end());
  Expect(std::adjacent_find(seen.begin(), seen.end()) == seen.end(),
         "no read is reported twice");
}

void TestCancellingEveryReadReportsThemAtOnceWithoutWaitingForTheWorker() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "queued.txt";
  WriteFile(file, "bytes\n");

  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  std::promise<void> entered;
  std::atomic<int> queued_hook_runs{0};
  {
    FileReadService service;
    Collector collector;
    const std::uint64_t busy = service.Begin({.path = file,
                                              .on_worker =
                                                  [&entered, released](std::string&) {
                                                    entered.set_value();
                                                    released.wait();
                                                  },
                                              .on_complete = collector.Sink(),
                                              .read_path = false});
    const std::uint64_t queued = service.Begin(
        {.path = file, .on_worker = [&](std::string&) { ++queued_hook_runs; }, .on_complete = collector.Sink()});
    entered.get_future().wait();

    service.CancelAll();
    Expect(collector.completions.size() == 2,
           "every read in flight is reported while its worker is still busy: the caller does not wait");
    for (const FileReadService::Completion& completion : collector.completions) {
      Expect(completion.status == Status::Cancelled && completion.bytes.empty(),
             "and is reported cancelled, with no bytes");
      Expect(completion.id == busy || completion.id == queued, "under the id it was posted with");
      Expect(completion.path == file, "and its path");
    }
    Expect(service.PendingCount() == 0, "nothing is owed once they are reported");

    release.set_value();
    service.FlushPendingReads();
    Expect(collector.completions.size() == 2, "what the worker finishes afterwards is not reported again");
    Expect(queued_hook_runs.load() == 0, "and a read cancelled before its turn does no work");
  }
}

void TestAReadThatFinishedBeforeTheCancelKeepsItsResult() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "done.txt";
  WriteFile(file, "bytes\n");

  FileReadService service;
  Collector collector;
  service.Begin({.path = file, .on_complete = collector.Sink()});
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!service.HasCompletions() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  service.CancelAll();
  Expect(collector.completions.size() == 1 && collector.completions.front().status == Status::Ok &&
             collector.completions.front().bytes == "bytes\n",
         "a read whose result was already waiting is delivered as it ended, once");
  Expect(service.PendingCount() == 0, "and nothing is owed");
}

void TestCancellingAnUnknownIdIsHarmless() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "main.txt";
  WriteFile(file, "hello");

  FileReadService service;
  Collector collector;
  service.Cancel(0);
  service.Cancel(999999);
  const std::uint64_t id = service.Begin({.path = file, .on_complete = collector.Sink()});
  service.FlushPendingReads();
  service.Cancel(id);

  Expect(collector.completions.size() == 1, "the real read still completed once");
  Expect(collector.completions.front().status == Status::Ok, "and succeeded");
}

void TestANoReadRequestRunsItsHookWithoutTouchingThePath() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path missing = temp_dir.path() / "not-there.txt";

  FileReadService service;
  Collector collector;
  bool hook_ran = false;
  bool hook_saw_empty = false;
  service.Begin({.path = missing,
                 .on_worker =
                     [&](std::string& bytes) {
                       hook_ran = true;
                       hook_saw_empty = bytes.empty();
                     },
                 .on_complete = collector.Sink(),
                 .read_path = false});
  service.FlushPendingReads();

  Expect(collector.completions.size() == 1, "one completion");
  Expect(collector.completions.front().status == Status::Ok,
         "a load with nothing to read is Ok, not Unreadable");
  Expect(collector.completions.front().path == missing, "and still names its path");
  Expect(hook_ran && hook_saw_empty, "the hook ran, with no bytes");
}

void TestAReadIsPendingUntilItsCompletionRuns() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path file = temp_dir.path() / "bom.txt";
  WriteFile(file, "bytes\n");

  FileReadService service;
  Collector collector;
  service.Begin({.path = file, .on_complete = collector.Sink()});
  Expect(service.PendingCount() == 1, "a posted read is pending");
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!service.HasCompletions() && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  Expect(service.HasCompletions(), "the worker finishes the read");
  Expect(service.PendingCount() == 1,
         "a read whose completion the main thread has not run is still pending (the soak's data oracle "
         "waits on this count for a reload to land)");
  Expect(service.DrainCompletions() == 1, "its completion runs");
  Expect(collector.completions.size() == 1, "and is reported");
  Expect(service.PendingCount() == 0, "a read whose completion ran is no longer pending");
}

void TestAFlushNeverReturnsBeforeTheCompletionLands() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path missing = temp_dir.path() / "not-there.txt";
  FileReadService service;
  int misses = 0;
  for (int attempt = 0; attempt < 2000; ++attempt) {
    Collector collector;
    service.Begin({.path = missing, .on_complete = collector.Sink(), .read_path = false});
    service.FlushPendingReads();
    if (collector.completions.size() != 1) {
      ++misses;
      service.FlushPendingReads();
      (void)service.DrainCompletions();
    }
    Expect(service.PendingCount() == 0, "a flushed read is no longer pending");
  }
  Expect(misses == 0, "every flush should deliver its read's completion; " + std::to_string(misses) +
                          " of 2000 returned first");
}

}

void RegisterFileReadServiceTests(std::vector<TestCase>& tests) {
  AddTest(tests, "FileReadService/AReadReturnsTheBytes", TestAReadReturnsTheBytes);
  AddTest(tests, "FileReadService/AReadIsPendingUntilItsCompletionRuns", TestAReadIsPendingUntilItsCompletionRuns);
  AddTest(tests, "FileReadService/AFlushNeverReturnsBeforeTheCompletionLands",
          TestAFlushNeverReturnsBeforeTheCompletionLands);
  AddTest(tests, "FileReadService/AnEmptyFileReadsAsEmptyAndSucceeds",
          TestAnEmptyFileReadsAsEmptyAndSucceeds);
  AddTest(tests, "FileReadService/UnreadableAndOversizedAreDistinctFromOk",
          TestUnreadableAndOversizedAreDistinctFromOk);
  AddTest(tests, "FileReadService/EveryPostedReadIsReportedExactlyOnce",
          TestEveryPostedReadIsReportedExactlyOnce);
  AddTest(tests, "FileReadService/ANoReadRequestRunsItsHookWithoutTouchingThePath",
          TestANoReadRequestRunsItsHookWithoutTouchingThePath);
  AddTest(tests, "FileReadService/CancellingEveryReadReportsThemAtOnceWithoutWaitingForTheWorker",
          TestCancellingEveryReadReportsThemAtOnceWithoutWaitingForTheWorker);
  AddTest(tests, "FileReadService/AReadThatFinishedBeforeTheCancelKeepsItsResult",
          TestAReadThatFinishedBeforeTheCancelKeepsItsResult);
  AddTest(tests, "FileReadService/CancellingAnUnknownIdIsHarmless",
          TestCancellingAnUnknownIdIsHarmless);
}

}
