#include "project/remote/HostListing.h"

#include <utility>
#include <vector>

#include "project/remote/MirrorReconcile.h"

namespace microide::project::remote {
namespace {

std::vector<std::string> PushedAndNeverListed(const MirrorStore& store, const std::vector<ManifestRow>& rows) {
  std::vector<std::string> paths;
  for (Unlisted& unlisted : AgainstListing(store, rows).unlisted) {
    if (unlisted.host_held == HostHeld::ThePushToo && store.Find(unlisted.path)->local_only) {
      paths.push_back(std::move(unlisted.path));
    }
  }
  return paths;
}

}

std::optional<HostListing> FetchHostListing(RemoteWorkspace& workspace, const MirrorStore& store, std::string* error) {
  std::optional<RemoteWorkspace::Manifest> manifest = workspace.FetchManifestSync(error);
  if (!manifest.has_value()) {
    return std::nullopt;
  }
  std::optional<std::set<std::string>> held =
      workspace.HeldByHostSync(PushedAndNeverListed(store, manifest->rows), error);
  if (!held.has_value()) {
    return std::nullopt;
  }
  return HostListing{std::move(*manifest), std::move(*held)};
}

}
