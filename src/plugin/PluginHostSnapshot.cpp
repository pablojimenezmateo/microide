#include "plugin/PluginHostInternal.h"
#include "plugin/PluginInstallRoot.h"

#include <algorithm>
#include <iterator>

namespace microide::plugin {

std::vector<OpenBufferRevision> PluginHost::Impl::OpenBuffers(
    const std::optional<PluginHost::ActiveBuffer>& active) const {
  std::vector<OpenBufferRevision> open;
  if (active.has_value() && !active->path.empty()) {
    open.push_back({.path = active->path, .content_revision = active->content_revision});
  }
  if (raw_callbacks.open_buffers) {
    std::ranges::move(raw_callbacks.open_buffers(), std::back_inserter(open));
  }
  return open;
}

PluginHostSnapshot PluginHost::Impl::CaptureSnapshot() const {
  PluginHostSnapshot snapshot;
  snapshot.project_root = published_.project_root;
  const std::optional<PluginHost::ActiveBuffer> active =
      raw_callbacks.active_buffer ? raw_callbacks.active_buffer() : std::nullopt;
  if (active.has_value() && !active->path.empty()) {
    snapshot.active_buffer = PluginHostSnapshot::ActiveBuffer{
        .path = active->path,
        .line = active->line,
        .column = active->column,
        .present = true,
    };
  }
  snapshot.open_buffers = OpenBuffers(active);
  if (raw_callbacks.get_setting) {
    snapshot.settings = ResolveSettingsSnapshot();
  }
  return snapshot;
}

PluginHostSnapshot PluginHost::Impl::CaptureReloadSnapshot(
    const std::filesystem::path& project_root, const PluginHost::ProjectLocality& locality) const {
  PluginHostSnapshot snapshot = CaptureSnapshot();
  snapshot.project_root = project_root.empty() ? std::filesystem::path{} : project_root.lexically_normal();
  snapshot.project_launcher = locality.launcher.get();
  snapshot.project_write_gate = locality.write_gate;
  snapshot.user_environment = ReadPluginUserEnvironment();
  snapshot.disabled_plugins = disabled_plugins;
  if (raw_callbacks.stored_settings) {
    snapshot.settings = std::make_shared<const ResolvedPluginSettings>(raw_callbacks.stored_settings());
  }
  return snapshot;
}

std::shared_ptr<const ResolvedPluginSettings> PluginHost::Impl::ResolveSettingsSnapshot() const {
  const bool have_revision = static_cast<bool>(raw_callbacks.settings_revision);
  const std::uint64_t settings_revision = have_revision ? raw_callbacks.settings_revision() : 0;
  if (have_revision && cached_settings_ != nullptr &&
      cached_settings_revision_ == settings_revision &&
      cached_settings_specs_revision_ == status_view_revision) {
    return cached_settings_;
  }

  auto resolved = std::make_shared<ResolvedPluginSettings>();
  resolved->reserve(published_.settings.size());
  for (const auto& spec : published_.settings) {
    if (const std::optional<std::string> value = raw_callbacks.get_setting(spec.id);
        value.has_value()) {
      resolved->emplace_back(spec.id, *value);
    }
  }

  std::shared_ptr<const ResolvedPluginSettings> immutable = std::move(resolved);
  if (have_revision) {
    cached_settings_ = immutable;
    cached_settings_revision_ = settings_revision;
    cached_settings_specs_revision_ = status_view_revision;
  }
  return immutable;
}

void PluginHost::Impl::RunOnWorkerDetached(PluginHostSnapshot snapshot, std::function<void()> fn,
                                           std::string coalesce_key) {
  if (worker_ == nullptr) {
    ExecuteWithContext(&snapshot, true, true, fn);
    return;
  }
  worker_->EnsureStarted();
  auto task = [this, snapshot = std::move(snapshot), fn = std::move(fn)]() mutable {
    ExecuteWithContext(&snapshot, false, false, fn);
  };
  if (coalesce_key.empty()) {
    worker_->Post(std::move(task));
  } else {
    worker_->PostLatest(std::move(coalesce_key), std::move(task));
  }
}

}
