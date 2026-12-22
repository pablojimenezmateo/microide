#include "project/ProjectId.h"

#include <optional>
#include <string_view>

#include "project/remote/RemoteHostSession.h"
#include "project/remote/RemoteProject.h"
#include "util/Fnv1a.h"
#include "util/PathMatch.h"

namespace microide::project {
namespace {

std::string LeafLabel(const std::filesystem::path& path) {
  std::filesystem::path scratch;
  std::string_view text = util::NormalizedPathView(path, scratch).native();
  while (text.size() > 1 && text.back() == '/') {
    text.remove_suffix(1);
  }
  const std::size_t slash = text.rfind('/');
  const std::string_view name = slash == std::string_view::npos ? text : text.substr(slash + 1);
  return std::string(name.empty() ? text : name);
}

}

std::string ProjectId::Label() const {
  if (const Remote* remote_id = remote()) {
    return LeafLabel(std::filesystem::path(remote_id->host_root));
  }
  const std::filesystem::path& root = local()->root;
  return root.empty() ? std::string() : LeafLabel(root);
}

std::string ProjectId::Location() const {
  if (const Remote* remote_id = remote()) {
    return remote_id->host + ":" + remote_id->host_root;
  }
  std::filesystem::path scratch;
  return util::NormalizedPathView(local()->root, scratch).string();
}

std::uint64_t ProjectId::FoldIdentity(std::uint64_t hash) const {
  if (const Remote* remote_id = remote()) {
    hash = util::Fnv1aByte(hash, 1u);
    hash = util::Fnv1aBytes(hash, remote_id->host);
    hash = util::Fnv1aByte(hash, 0u);
    return util::Fnv1aBytes(hash, remote_id->host_root);
  }
  return util::Fnv1aBytes(util::Fnv1aByte(hash, 0u), local()->root.native());
}

std::filesystem::path ProjectId::IoRoot() const {
  if (const Remote* remote_id = remote()) {
    return remote::RemoteProject::DefaultTree(remote_id->host, remote_id->host_root);
  }
  return local()->root;
}

ProjectId ResolveProjectId(const std::filesystem::path& io_root) {
  for (std::filesystem::path tree = io_root; tree.has_relative_path(); tree = tree.parent_path()) {
    const std::optional<remote::RemoteProjectRecord> record = remote::RemoteProject::ReadRecord(tree);
    if (!record.has_value()) {
      continue;
    }
    const std::optional<remote::RemoteHostTarget> target =
        remote::ParseRemoteHostTarget(record->host, nullptr);
    if (target.has_value() &&
        remote::RemoteProject::DefaultTree(target->Display(), record->host_root) == tree) {
      const std::filesystem::path host_root(record->host_root);
      return ProjectId::ForRemote(target->Display(),
                                  tree == io_root ? record->host_root
                                                  : (host_root / io_root.lexically_relative(tree)).generic_string());
    }
  }
  return ProjectId::ForLocal(io_root);
}

}
