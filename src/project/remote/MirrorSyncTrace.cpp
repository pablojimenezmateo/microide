#include "project/remote/MirrorSyncTrace.h"

#include <format>

#include "project/remote/RemoteTrace.h"
#include "util/Log.h"

namespace microide::project::remote {

std::string_view HashPrefix(const std::optional<util::ContentHash>& hash, std::string& scratch) {
  scratch = hash.has_value() ? hash->Hex().substr(0, 12) : "-";
  return scratch;
}

void TraceMirror(std::string_view event, std::string_view path, const MirrorStore::Entry* entry,
                 std::string_view detail) {
  if (!RemoteTraceEnabled()) {
    return;
  }
  if (entry == nullptr) {
    util::Log(std::format("microide mirror-sync: {} path={} entry=none {}", event, path, detail));
    return;
  }
  std::string base;
  std::string remote;
  util::Log(std::format(
      "microide mirror-sync: {} path={} base={} remote={} has_remote={} local_only={} push_pending={} "
      "conflict={} blocked={} pushed_manifest={} {}",
      event, path, HashPrefix(entry->base, base),
      HashPrefix(entry->has_remote ? std::optional(entry->remote.hash) : std::nullopt, remote),
      entry->has_remote ? 1 : 0, entry->local_only ? 1 : 0, entry->push_pending ? 1 : 0, entry->conflict ? 1 : 0,
      entry->blocked.empty() ? "-" : "\"" + entry->blocked + "\"", entry->pushed_manifest, detail));
}

void TraceListing(const ListingTrace& trace) {
  if (!RemoteTraceEnabled()) {
    return;
  }
  util::Log(std::format(
      "microide mirror-sync: {} manifest={} stored_manifest={} rows={} gone={} pulls={} deletes={} restores={} "
      "held={} branch_event={}",
      trace.event, trace.manifest, trace.stored_manifest, trace.rows, trace.gone, trace.pulls, trace.deletes,
      trace.restores, trace.held, trace.branch_event ? 1 : 0));
}

std::string PullOutcome(const FileOpResult& result, const util::ContentHash& fetched) {
  if (!RemoteTraceEnabled()) {
    return {};
  }
  std::string hash;
  std::string current;
  return std::format("status={} fetched={} here={} error=\"{}\"",
                     result.ok() ? "ok" : result.status == FileOpResult::Status::Conflict ? "conflict" : "error",
                     HashPrefix(fetched, hash), HashPrefix(result.current, current), result.error);
}

std::string WriteOutcome(const RemoteWorkspace::WriteResult& result) {
  using Status = RemoteWorkspace::WriteResult::Status;
  std::string hash;
  return std::format("status={} hash={} unreachable={} may_have_applied={} refused={} manifest={} error=\"{}\"",
                     result.status == Status::Ok         ? "ok"
                     : result.status == Status::Conflict ? "conflict"
                                                         : "error",
                     HashPrefix(result.hash, hash), result.unreachable ? 1 : 0, result.may_have_applied ? 1 : 0,
                     result.blocked ? 1 : 0, result.manifest_id, result.error);
}

}
