#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "project/remote/MirrorObjects.h"
#include "project/remote/MirrorPullSchedule.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/RemoteProtocol.h"
#include "project/remote/RemoteWorkspace.h"
#include "util/SerialWorkQueue.h"

namespace microide::project::remote {

class MirrorPuller {
 public:
  struct Engine {
    std::function<void(std::string_view, MirrorStore::Entry)> put_entry;
    std::function<void(std::string)> set_error;
    std::function<void()> changed;
    std::function<void()> list_pending;
    std::function<void(const std::vector<std::string>& paths)> materialized;
    std::function<bool(std::string_view path, const Precondition& expect)> keep_replaced;
    std::function<void(const std::string& path, std::string_view reason)> note_unreadable;
    std::function<void()> tree_written;
    std::function<void(const std::vector<std::string>& paths)> host_no_longer_has;
    std::function<std::uint64_t()> epoch;
    std::function<void()> begin_transfer;
    std::function<void()> end_transfer;
    std::function<void()> pulls_released;
    std::function<void()> run_drained;
  };

  MirrorPuller(RemoteWorkspace& workspace, MirrorStore& store, MirrorObjects& objects, util::SerialWorkQueue& queue,
               MirrorPullSchedule::Limits limits, std::filesystem::path incoming, Engine engine);

  void Detach();

  void Run(std::vector<MirrorPullSchedule::Item> pulls, std::function<void()> on_done);
  void PullNow(std::vector<MirrorPullSchedule::Item> items, Lane lane);
  void StreamPriorityPull(std::string path, std::function<void()> done);

  [[nodiscard]] bool idle() const { return pulls_.idle(); }
  [[nodiscard]] bool nothing_underway() const { return pulls_.nothing_underway(); }
  [[nodiscard]] std::size_t pulled_as_delta() const { return pulled_as_delta_.load(std::memory_order_relaxed); }
  [[nodiscard]] std::size_t pulled_from_store() const { return pulled_from_store_.load(std::memory_order_relaxed); }

 private:
  struct Alive {
    explicit Alive(MirrorPuller* owner) : puller(owner) {}
    std::mutex mutex;
    MirrorPuller* puller;
  };

  [[nodiscard]] bool StillWanted(const MirrorPullSchedule::Item& item) const;
  void LaunchPulls(const MirrorPullSchedule::RunPtr& run);
  void ReleasePulls(const MirrorPullSchedule::Claims& claims, MirrorPullSchedule::End end);
  void ApplyFetched(std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects, const std::string& error,
                    std::uint64_t issued_epoch, const MirrorPullSchedule::Claims& planned = {});
  std::filesystem::path NextIncomingFile();
  std::vector<RemoteWorkspace::FetchedObject> FillFromStore(std::vector<MirrorPullSchedule::Item>& items);
  static void PullsArrived(const std::shared_ptr<Alive>& alive, MirrorPullSchedule::RunPtr run, std::uint64_t epoch,
                           MirrorPullSchedule::Claims claims,
                           std::optional<std::vector<RemoteWorkspace::FetchedObject>> objects, std::string error);

  RemoteWorkspace& workspace_;
  MirrorStore& store_;
  MirrorObjects& objects_;
  util::SerialWorkQueue& queue_;
  MirrorPullSchedule pulls_;
  std::filesystem::path incoming_;
  Engine engine_;
  std::shared_ptr<Alive> alive_;
  std::atomic<std::size_t> pulled_as_delta_{0};
  std::atomic<std::size_t> pulled_from_store_{0};
};

}
