#include "project/remote/MirrorPush.h"

#include <algorithm>
#include <set>
#include <system_error>
#include <utility>

namespace microide::project::remote {

std::uint64_t SizeHere(const std::filesystem::path& file) {
  std::error_code error;
  const std::uintmax_t size = std::filesystem::file_size(file, error);
  return error ? 0 : size;
}

namespace {

void NoteUnacknowledged(MirrorStore::Entry& entry, const util::ContentHash& sent) {
  if (std::ranges::find(entry.unacknowledged, sent) != entry.unacknowledged.end()) {
    return;
  }
  entry.unacknowledged.push_back(sent);
  if (entry.unacknowledged.size() > MirrorStore::kMaxUnacknowledgedPushes) {
    entry.unacknowledged.erase(entry.unacknowledged.begin());
  }
}

void HostHolds(MirrorStore::Entry& entry, const RemoteWorkspace::WriteResult& result) {
  entry.base = result.hash;
  entry.conflict = false;
  entry.renamed_from.clear();
  entry.blocked.clear();
  entry.pushed_manifest = result.manifest_id;
  if (entry.has_remote) {
    entry.remote.hash = *result.hash;
  }
}

}

bool IsAnUnansweredPush(const MirrorStore::Entry& entry, const util::ContentHash& listed) {
  return !entry.conflict && std::ranges::find(entry.unacknowledged, listed) != entry.unacknowledged.end();
}

void AgreeOnAPushTheHostHolds(MirrorStore::Entry& entry) {
  if (IsAnUnansweredPush(entry, entry.remote.hash)) {
    entry.base = entry.remote.hash;
    entry.local_known = false;
    entry.unacknowledged.clear();
  }
}

RemoteWorkspace::FileWrite MirrorPush::Write() const {
  return {.path = path,
          .content = content,
          .expect = entry.base.has_value() ? Precondition::Of(*entry.base) : Precondition::NotThere(),
          .mode = entry.has_remote && entry.remote.mode != 0 ? std::optional(entry.remote.mode) : std::nullopt};
}

MirrorStore::Entry MirrorPush::EntryWhileUnanswered() const {
  MirrorStore::Entry unanswered = entry;
  NoteUnacknowledged(unanswered, sent);
  return unanswered;
}

std::vector<std::vector<std::string>> PushBatches(std::vector<std::string> paths, const std::filesystem::path& tree,
                                                  PushLimits limits) {
  std::vector<std::vector<std::string>> batches;
  std::set<std::string> taken;
  std::uint64_t bytes = 0;
  for (std::string& path : paths) {
    if (!taken.insert(path).second) {
      continue;
    }
    const std::uint64_t size = SizeHere(tree / path);
    if (batches.empty() || batches.back().size() >= limits.files || bytes + size > limits.bytes) {
      batches.emplace_back();
      bytes = 0;
    }
    bytes += size;
    batches.back().push_back(std::move(path));
  }
  return batches;
}

PushSettled SettlePush(MirrorPush& push, const RemoteWorkspace::WriteResult& result, const MirrorStore& store,
                       MirrorObjects& objects) {
  using Status = RemoteWorkspace::WriteResult::Status;
  MirrorStore::Entry& entry = push.entry;
  PushSettled settled;
  const bool own_unacknowledged =
      result.hash.has_value() && std::ranges::find(entry.unacknowledged, *result.hash) != entry.unacknowledged.end();
  if (!result.unreachable) {
    entry.unacknowledged.clear();
  }
  if (result.status == Status::Ok && result.hash.has_value()) {
    objects.Put(*result.hash, push.content);
    HostHolds(entry, result);
    entry.push_pending = false;
    if (entry.has_remote) {
      entry.remote.size = push.content.size();
    } else {
      entry.local_only = true;
    }
    entry.local_known = false;
    if (store.CheckLocal(push.path, entry) != MirrorStore::LocalState::MatchesBase) {
      entry.push_pending = true;
      settled.push_again = true;
    }
  } else if (result.status == Status::Conflict && result.hash == std::optional(push.sent)) {
    objects.Put(push.sent, push.content);
    HostHolds(entry, result);
    entry.push_pending = false;
  } else if (result.status == Status::Conflict && own_unacknowledged) {
    HostHolds(entry, result);
    settled.push_again = true;
  } else if (result.status == Status::Conflict) {
    entry.blocked.clear();
    entry.conflict = true;
    if (!result.hash.has_value()) {
      entry.has_remote = false;
    }
  } else {
    if (result.may_have_applied) {
      objects.Put(push.sent, push.content);
      NoteUnacknowledged(entry, push.sent);
    }
    if (result.blocked && !result.unreachable) {
      entry.blocked = result.error.empty() ? "the host refused the write" : result.error;
    } else {
      settled.error = result.error;
    }
  }
  return settled;
}

}
