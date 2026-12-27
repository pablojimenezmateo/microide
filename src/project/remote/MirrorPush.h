#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "project/remote/MirrorObjects.h"
#include "project/remote/MirrorStore.h"
#include "project/remote/RemoteWorkspace.h"
#include "util/ContentHash.h"

namespace microide::project::remote {

struct MirrorPush {
  std::string path;
  MirrorStore::Entry entry;
  std::string content;
  util::ContentHash sent;

  [[nodiscard]] RemoteWorkspace::FileWrite Write() const;
  [[nodiscard]] MirrorStore::Entry EntryWhileUnanswered() const;
};

[[nodiscard]] bool IsAnUnansweredPush(const MirrorStore::Entry& entry, const util::ContentHash& listed);
void AgreeOnAPushTheHostHolds(MirrorStore::Entry& entry);

[[nodiscard]] std::uint64_t SizeHere(const std::filesystem::path& file);

inline constexpr std::uint64_t kMaxPushBytes = 256u * 1024 * 1024;

struct PushLimits {
  std::size_t files = 64;
  std::uint64_t bytes = 1024 * 1024;
};

[[nodiscard]] std::vector<std::vector<std::string>> PushBatches(std::vector<std::string> paths,
                                                                const std::filesystem::path& tree, PushLimits limits);

struct PushSettled {
  bool push_again = false;
  std::string error;
};

[[nodiscard]] PushSettled SettlePush(MirrorPush& push, const RemoteWorkspace::WriteResult& result,
                                     const MirrorStore& store, MirrorObjects& objects);

}
