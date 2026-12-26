#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "project/remote/MirrorStore.h"
#include "project/remote/RemoteWorkspace.h"
#include "project/remote/TreeFiles.h"
#include "util/ContentHash.h"

namespace microide::project::remote {

std::string_view HashPrefix(const std::optional<util::ContentHash>& hash, std::string& scratch);

void TraceMirror(std::string_view event, std::string_view path, const MirrorStore::Entry* entry,
                 std::string_view detail = {});

struct ListingTrace {
  std::string_view event;
  std::uint64_t manifest = 0;
  std::uint64_t stored_manifest = 0;
  std::size_t rows = 0;
  std::size_t gone = 0;
  std::size_t pulls = 0;
  std::size_t deletes = 0;
  std::size_t restores = 0;
  std::size_t held = 0;
  bool branch_event = false;
};

void TraceListing(const ListingTrace& trace);

[[nodiscard]] std::string PullOutcome(const FileOpResult& result, const util::ContentHash& fetched);
[[nodiscard]] std::string WriteOutcome(const RemoteWorkspace::WriteResult& result);

}
