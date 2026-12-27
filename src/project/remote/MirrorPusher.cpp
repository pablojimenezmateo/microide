#include "project/remote/MirrorPusher.h"

#include <cstddef>
#include <mutex>
#include <utility>

#include "project/remote/MirrorTrace.h"
#include "project/remote/TreeFiles.h"
#include "util/ContentHash.h"

namespace microide::project::remote {

MirrorPusher::MirrorPusher(RemoteWorkspace& workspace, MirrorStore& store, MirrorObjects& objects, PushLimits limits,
                           Engine engine)
    : workspace_(workspace), store_(store), objects_(objects), limits_(limits), engine_(std::move(engine)) {}

void MirrorPusher::PushAll(std::vector<std::string> paths) {
  for (const std::vector<std::string>& batch : PushBatches(std::move(paths), store_.tree(), limits_)) {
    PushBatch(batch);
  }
}

std::optional<MirrorPush> MirrorPusher::ReadPush(const std::string& path) {
  std::lock_guard path_lock(store_.PathLock(path));
  const MirrorStore::Entry* held = store_.Find(path);
  if (held == nullptr || !held->push_pending) {
    return std::nullopt;
  }
  if (engine_.push_waits(path, SizeHere(store_.tree() / path))) {
    return std::nullopt;
  }
  MirrorPush push{.path = path, .entry = *held, .content = {}, .sent = {}};
  const FileOpResult read = ReadTreeFile(store_.tree(), path, kMaxPushBytes,
                                         [&](std::string_view chunk) { push.content.append(chunk); });
  if (!read.ok()) {
    push.entry.push_pending = false;
    TraceMirror("push-skipped-unreadable-here", path, &push.entry, read.error);
    engine_.put_entry(path, std::move(push.entry));
    if (read.status == FileOpResult::Status::Error) {
      engine_.set_error(read.error);
    }
    engine_.changed();
    return std::nullopt;
  }
  push.sent = util::HashContent(push.content);
  return push;
}

void MirrorPusher::RecordUnanswered(const std::vector<MirrorPush>& batch) {
  for (const MirrorPush& push : batch) {
    objects_.Put(push.sent, push.content);
    engine_.put_entry(push.path, push.EntryWhileUnanswered());
  }
  engine_.save_now();
}

void MirrorPusher::PushBatch(const std::vector<std::string>& paths) {
  std::vector<MirrorPush> batch;
  std::vector<RemoteWorkspace::FileWrite> writes;
  batch.reserve(paths.size());
  writes.reserve(paths.size());
  for (const std::string& path : paths) {
    if (std::optional<MirrorPush> push = ReadPush(path)) {
      writes.push_back(batch.emplace_back(std::move(*push)).Write());
    }
  }
  if (batch.empty()) {
    return;
  }
  const std::vector<RemoteWorkspace::WriteResult> results = workspace_.WriteFilesSync(writes, [&] {
    if (batch.size() > 1) {
      RecordUnanswered(batch);
    }
  });
  for (std::size_t index = 0; index < batch.size(); ++index) {
    MirrorPush& push = batch[index];
    PushSettled settled = SettlePush(push, results[index], store_, objects_);
    if (!settled.error.empty()) {
      engine_.set_error(std::move(settled.error));
    }
    TraceMirror("push", push.path, &push.entry, WriteOutcome(results[index]));
    engine_.put_entry(push.path, std::move(push.entry));
    if (settled.push_again) {
      engine_.push_later(push.path);
    }
  }
  engine_.list_pending();
  engine_.save();
  engine_.changed();
}

}
