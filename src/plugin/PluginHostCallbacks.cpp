#include "plugin/PluginHostInternal.h"

#include <algorithm>

#include "util/PathMatch.h"

namespace microide::plugin {

namespace {

bool GuardWithSnapshot(const PluginHostSnapshot& seen, PluginHost::WorkspaceEditRequest* request) {
  if (request->path.empty() && !seen.active_buffer.present) {
    return true;
  }
  const std::filesystem::path target =
      request->path.empty() ? seen.active_buffer.path : util::NormalizedPath(request->path);
  const auto open = std::ranges::find(seen.open_buffers, target, &OpenBufferRevision::path);
  if (open == seen.open_buffers.end()) {
    return false;
  }
  request->has_staleness_guard = true;
  request->guard_path = open->path;
  request->captured_content_revision = open->content_revision;
  return true;
}

std::shared_ptr<OwnEditRevisions> OwnEditsOfThisCall() {
  if (g_exec.own_edits == nullptr) {
    g_exec.own_edits = std::make_shared<OwnEditRevisions>();
  }
  return g_exec.own_edits;
}

}

void PluginHost::Impl::ApplyEditAfterItsCall(const std::string& owner, WorkspaceEditRequest request,
                                             OwnEditRevisions& own_edits) {
  const std::pair<std::string, std::filesystem::path> edited{owner, request.guard_path};
  if (const auto own = own_edits.find(edited); own != own_edits.end()) {
    request.captured_content_revision = own->second;
  }
  if (!raw_callbacks.apply_workspace_edit(owner, request)) {
    RecordMessage(owner + ": an edit of " + request.guard_path.filename().string() +
                             " was not applied: the file changed or closed after the call, or the edits overlap");
    return;
  }
  const std::vector<OpenBufferRevision> open =
      OpenBuffers(raw_callbacks.active_buffer ? raw_callbacks.active_buffer() : std::nullopt);
  if (const auto now = std::ranges::find(open, request.guard_path, &OpenBufferRevision::path); now != open.end()) {
    own_edits[edited] = now->content_revision;
  }
}

PluginHost::Callbacks PluginHost::Impl::BuildRoutedCallbacks() {
  Callbacks routed;

  if (raw_callbacks.active_buffer) {
    routed.active_buffer = [this]() { return ResolveActiveBuffer(); };
  }
  if (raw_callbacks.get_setting) {
    routed.get_setting = [this](std::string_view id) { return ResolveSetting(id); };
  }
  if (raw_callbacks.is_command_name_available) {
    routed.is_command_name_available = [this](std::string_view name) -> bool {
      return g_exec.allow_registration && raw_callbacks.is_command_name_available(name);
    };
  }

  if (raw_callbacks.open_file) {
    routed.open_file = [this](const OpenFileRequest& request) -> bool {
      if (g_exec.direct) {
        return raw_callbacks.open_file(request);
      }
      ApplyHostMutation([this, request]() { raw_callbacks.open_file(request); });
      return true;
    };
  }
  if (raw_callbacks.show_sidebar) {
    routed.show_sidebar = [this](std::string_view id) -> bool {
      if (g_exec.direct) {
        return raw_callbacks.show_sidebar(id);
      }
      ApplyHostMutation([this, id = std::string(id)]() { raw_callbacks.show_sidebar(id); });
      return true;
    };
  }
  if (raw_callbacks.publish_diagnostics) {
    routed.publish_diagnostics = [this](std::string_view owner, const std::filesystem::path& path,
                                        std::vector<editor::Diagnostic> diagnostics) {
      ApplyHostMutation([this, owner = std::string(owner), path,
                         diagnostics = std::move(diagnostics)]() mutable {
        raw_callbacks.publish_diagnostics(owner, path, std::move(diagnostics));
      });
    };
  }
  if (raw_callbacks.clear_file_diagnostics) {
    routed.clear_file_diagnostics = [this](std::string_view owner,
                                           const std::filesystem::path& path) {
      ApplyHostMutation([this, owner = std::string(owner), path]() {
        raw_callbacks.clear_file_diagnostics(owner, path);
      });
    };
  }
  if (raw_callbacks.clear_owner_diagnostics) {
    routed.clear_owner_diagnostics = [this](std::string_view owner) {
      ApplyHostMutation(
          [this, owner = std::string(owner)]() { raw_callbacks.clear_owner_diagnostics(owner); });
    };
  }
  if (raw_callbacks.publish_decorations) {
    routed.publish_decorations = [this](std::string_view owner, const std::filesystem::path& path,
                                        editor::PluginDecorationData decorations) {
      ApplyHostMutation([this, owner = std::string(owner), path,
                         decorations = std::move(decorations)]() mutable {
        raw_callbacks.publish_decorations(owner, path, std::move(decorations));
      });
    };
  }
  if (raw_callbacks.clear_file_decorations) {
    routed.clear_file_decorations = [this](std::string_view owner,
                                           const std::filesystem::path& path) {
      ApplyHostMutation([this, owner = std::string(owner), path]() {
        raw_callbacks.clear_file_decorations(owner, path);
      });
    };
  }
  if (raw_callbacks.clear_owner_decorations) {
    routed.clear_owner_decorations = [this](std::string_view owner) {
      ApplyHostMutation(
          [this, owner = std::string(owner)]() { raw_callbacks.clear_owner_decorations(owner); });
    };
  }
  if (raw_callbacks.publish_surface) {
    routed.publish_surface = [this](std::string_view owner, std::string_view surface_id,
                                    editor::SurfaceContent content) {
      ApplyHostMutation([this, owner = std::string(owner), surface_id = std::string(surface_id),
                         content = std::move(content)]() mutable {
        raw_callbacks.publish_surface(owner, surface_id, std::move(content));
      });
    };
  }
  if (raw_callbacks.clear_surface) {
    routed.clear_surface = [this](std::string_view owner, std::string_view surface_id) {
      ApplyHostMutation(
          [this, owner = std::string(owner), surface_id = std::string(surface_id)]() {
            raw_callbacks.clear_surface(owner, surface_id);
          });
    };
  }
  if (raw_callbacks.clear_owner_surfaces) {
    routed.clear_owner_surfaces = [this](std::string_view owner) {
      ApplyHostMutation(
          [this, owner = std::string(owner)]() { raw_callbacks.clear_owner_surfaces(owner); });
    };
  }
  if (raw_callbacks.decode_raster) {
    routed.decode_raster = [this](std::uint64_t hash, int format, std::vector<std::byte> bytes,
                                  int width, int height) {
      ApplyHostMutation([this, hash, format, bytes = std::move(bytes), width, height]() mutable {
        raw_callbacks.decode_raster(hash, format, std::move(bytes), width, height);
      });
    };
  }
  if (raw_callbacks.apply_workspace_edit) {
    routed.apply_workspace_edit = [this](std::string_view owner,
                                         const WorkspaceEditRequest& request) -> bool {
      if (g_exec.direct) {
        return raw_callbacks.apply_workspace_edit(owner, request);
      }
      WorkspaceEditRequest guarded = request;
      if (g_exec.snapshot != nullptr && !GuardWithSnapshot(*g_exec.snapshot, &guarded)) {
        return false;
      }
      ApplyHostMutation([this, owner = std::string(owner), guarded = std::move(guarded),
                         own_edits = OwnEditsOfThisCall()]() { ApplyEditAfterItsCall(owner, guarded, *own_edits); });
      return true;
    };
  }
  if (raw_callbacks.publish_ghost_text) {
    routed.publish_ghost_text = [this](std::string_view owner, const GhostTextRequest& request) {
      ApplyHostMutation([this, owner = std::string(owner), request]() {
        raw_callbacks.publish_ghost_text(owner, request);
      });
    };
  }
  if (raw_callbacks.clear_ghost_text) {
    routed.clear_ghost_text = [this](std::string_view owner) {
      ApplyHostMutation(
          [this, owner = std::string(owner)]() { raw_callbacks.clear_ghost_text(owner); });
    };
  }
  if (raw_callbacks.error_sink) {
    routed.error_sink = [this](const std::string& message) {
      ApplyHostMutation([this, message]() { raw_callbacks.error_sink(message); });
    };
  }
  if (raw_callbacks.log_sink) {
    routed.log_sink = [this](const std::string& message) {
      ApplyHostMutation([this, message]() { raw_callbacks.log_sink(message); });
    };
  }
  if (raw_callbacks.request_status_redraw) {
    routed.request_status_redraw = [this]() {
      ApplyHostMutation([this]() { raw_callbacks.request_status_redraw(); });
    };
  }
  if (raw_callbacks.show_notification) {
    routed.show_notification = [this](const std::string& level, const std::string& message) {
      ApplyHostMutation([this, level, message]() { raw_callbacks.show_notification(level, message); });
    };
  }

  return routed;
}

}
