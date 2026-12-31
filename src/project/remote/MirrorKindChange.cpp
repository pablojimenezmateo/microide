#include "project/remote/MirrorKindChange.h"

#include <string_view>

#include "project/remote/TreeFiles.h"
#include "util/PathMatch.h"

namespace microide::project::remote {
namespace {

bool RemoveHeldLink(const MirrorStore& store, std::string_view path) {
  const MirrorStore::Entry* held = store.Find(path);
  return held != nullptr && held->has_remote && held->remote.kind == ManifestEntryKind::Symlink &&
         RemoveTreeLinkTo(store.tree(), path, held->remote.link_target);
}

}

std::vector<std::string> RemoveLinksTheHostReplaced(const MirrorStore& store, const std::vector<ManifestRow>& rows) {
  std::vector<std::string> now_folders;
  std::string_view folder_seen;
  for (const ManifestRow& row : rows) {
    if (row.kind == ManifestEntryKind::File || row.kind == ManifestEntryKind::Submodule) {
      (void)RemoveHeldLink(store, row.path);
    }
    const std::string_view folder = util::NormalizedParentDirectoryView(row.path);
    if (folder == folder_seen) {
      continue;
    }
    folder_seen = folder;
    for (std::string_view above = folder; !above.empty(); above = util::NormalizedParentDirectoryView(above)) {
      if (RemoveHeldLink(store, above)) {
        now_folders.emplace_back(above);
      }
    }
  }
  return now_folders;
}

std::vector<std::string> MakeLinksAndFolders(const MirrorStore& store, const MirrorPlan& plan) {
  for (const std::string& path : plan.replaced_folders) {
    RemoveEmptyTreeFolders(store.tree(), path);
  }
  std::vector<std::string> linked;
  for (const MirrorPlan::Link& link : plan.links) {
    if (link.replaces.has_value()) {
      (void)DeleteTreeEntry(store.tree(), link.path, Precondition::Of(*link.replaces));
    }
    if (MakeTreeSymlink(store.tree(), link.path, link.target).ok()) {
      linked.push_back(link.path);
    }
  }
  for (const std::string& path : plan.directories) {
    (void)MakeTreeDirectory(store.tree(), path);
  }
  return linked;
}

}
