#include "workspace/persistence/PersistedRecordDump.h"

#include "persistence/PersistedRecord.h"
#include "persistence/PersistedRecordReader.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"

#include <cstddef>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include "util/ErrorOut.h"

namespace microide::persistence {
namespace {

std::string ReaderErrorToString(PersistedRecordReaderError error) {
  switch (error) {
    case PersistedRecordReaderError::None: return "none";
    case PersistedRecordReaderError::NotFound: return "not_found";
    case PersistedRecordReaderError::ReadFailed: return "read_failed";
    case PersistedRecordReaderError::ParseFailed: return "parse_failed";
    case PersistedRecordReaderError::UnsupportedVersion: return "unsupported_version";
  }
  return "unknown";
}

void AppendProjectSessionSummary(const workspace::PersistedProjectSessionState& state,
                                 std::ostringstream& stream) {
  stream << "decoded.project_session.sidebar_visible: " << (state.sidebar_visible ? "true" : "false")
         << '\n';
  stream << "decoded.project_session.sidebar_width: " << state.sidebar_width << '\n';
  stream << "decoded.project_session.bottom_panel_height: " << state.bottom_panel_height << '\n';
  stream << "decoded.project_session.focused_group_index: " << state.focused_group_index << '\n';
  stream << "decoded.project_session.group_count: " << state.groups.size() << '\n';
  std::size_t tab_count = 0;
  for (const auto& group : state.groups) {
    tab_count += group.tabs.size();
  }
  stream << "decoded.project_session.tab_count: " << tab_count << '\n';
}

void AppendUserConfigSummary(const workspace::PersistedUserConfigState& state,
                             std::ostringstream& stream) {
  stream << "decoded.user_config.ui_scale: " << state.ui_scale << '\n';
  stream << "decoded.user_config.settings_count: " << state.settings.size() << '\n';
  stream << "decoded.user_config.disabled_keybindings_count: "
         << state.disabled_keybinding_ids.size() << '\n';
}

void AppendProjectConfigSummary(const workspace::PersistedProjectConfigState& state,
                                std::ostringstream& stream) {
  stream << "decoded.project_config.settings_count: " << state.settings.size() << '\n';
}

void AppendWorkspaceSessionSummary(const workspace::PersistedWorkspaceSessionState& state,
                                   std::ostringstream& stream) {
  stream << "decoded.workspace_session.active_project_index: " << state.active_project_index << '\n';
  const bool has_ids = !state.projects.empty();
  stream << "decoded.workspace_session.project_count: "
         << (has_ids ? state.projects.size() : state.project_roots.size()) << '\n';
  for (std::size_t i = 0; i < state.projects.size(); ++i) {
    const project::ProjectId& id = state.projects[i];
    stream << "decoded.workspace_session.project[" << i << "]: " << (id.IsRemote() ? "remote " : "local ")
           << id.Location() << '\n';
  }
  if (!has_ids) {
    for (std::size_t i = 0; i < state.project_roots.size(); ++i) {
      stream << "decoded.workspace_session.project[" << i << "]: path " << state.project_roots[i].string()
             << '\n';
    }
  }
}

void AppendDebugStateSummary(const workspace::PersistedDebugState& state, std::ostringstream& stream) {
  std::size_t breakpoint_count = 0;
  for (const workspace::PersistedFileBreakpoints& file : state.files) {
    breakpoint_count += file.breakpoints.size();
  }
  stream << "decoded.debug_state.breakpoint_file_count: " << state.files.size() << '\n';
  stream << "decoded.debug_state.breakpoint_count: " << breakpoint_count << '\n';
  stream << "decoded.debug_state.function_breakpoint_count: " << state.function_breakpoints.size() << '\n';
  stream << "decoded.debug_state.watch_expression_count: " << state.watch_expressions.size() << '\n';
  stream << "decoded.debug_state.selected_launch_config_index: " << state.selected_launch_config_index << '\n';
  for (std::size_t i = 0; i < state.launch_configs.size(); ++i) {
    stream << "decoded.debug_state.launch_config[" << i << "]: " << state.launch_configs[i].name << '\n';
  }
  for (const workspace::PersistedExceptionFilterChoice& choice : state.exception_filter_choices) {
    stream << "decoded.debug_state.exception_filters[" << choice.adapter << "]: " << choice.enabled.size()
           << " enabled\n";
  }
}

void AppendRecentsSummary(const workspace::PersistedMruState& state, std::ostringstream& stream) {
  stream << "decoded.recents.project_count: "
         << (state.recent_projects.empty() ? state.recent_project_roots.size() : state.recent_projects.size()) << '\n';
  stream << "decoded.recents.file_count: " << state.recent_files.size() << '\n';
}

void AppendDecodedSummary(std::uint32_t capability_flags,
                          std::span<const std::byte> body,
                          std::ostringstream& stream) {
  if (capability_flags == 1u) {
    workspace::PersistedUserConfigState state;
    if (workspace::DecodeUserConfigRecord(body, &state)) {
      AppendUserConfigSummary(state, stream);
    } else {
      stream << "decoded.error: failed_to_decode_user_config\n";
    }
    return;
  }
  if (capability_flags == 2u) {
    workspace::PersistedProjectConfigState state;
    if (workspace::DecodeProjectConfigRecord(body, &state)) {
      AppendProjectConfigSummary(state, stream);
    } else {
      stream << "decoded.error: failed_to_decode_project_config\n";
    }
    return;
  }
  if (capability_flags == 3u) {
    workspace::PersistedProjectSessionState state;
    if (workspace::DecodeProjectSessionRecord(body, &state)) {
      AppendProjectSessionSummary(state, stream);
    } else {
      stream << "decoded.error: failed_to_decode_project_session\n";
    }
    return;
  }
  if (capability_flags == 4u) {
    workspace::PersistedWorkspaceSessionState state;
    if (workspace::DecodeWorkspaceSessionRecord(body, &state)) {
      AppendWorkspaceSessionSummary(state, stream);
    } else {
      stream << "decoded.error: failed_to_decode_workspace_session\n";
    }
    return;
  }
  if (capability_flags == 5u) {
    workspace::PersistedDebugState state;
    if (workspace::DecodeDebugStateRecord(body, &state)) {
      AppendDebugStateSummary(state, stream);
    } else {
      stream << "decoded.error: failed_to_decode_debug_state\n";
    }
    return;
  }
  if (capability_flags == 6u) {
    workspace::PersistedMruState state;
    if (workspace::DecodeMruRecord(body, &state)) {
      AppendRecentsSummary(state, stream);
    } else {
      stream << "decoded.error: failed_to_decode_recents\n";
    }
    return;
  }
  stream << "decoded.info: unsupported_capability_flags\n";
}

}

bool DumpPersistedRecordFile(const std::filesystem::path& path,
                             std::string* output,
                             std::string* error) {
  if (output == nullptr) {
    return util::Fail(error, "invalid_output_buffer");
  }
  output->clear();
  util::ClearError(error);

  PersistedRecordReaderError read_error = PersistedRecordReaderError::None;
  const std::optional<PersistedRecordReadResult> result =
      PersistedRecordReader::ReadFile(path, &read_error);
  if (!result.has_value()) {
    return util::Fail(error, ReaderErrorToString(read_error));
  }

  std::ostringstream stream;
  stream << "path: " << path.lexically_normal().string() << '\n';
  stream << "version: " << result->header.version << '\n';
  stream << "capability_flags: " << result->header.capability_flags << '\n';
  stream << "crc32c: 0x" << std::hex << std::setw(8) << std::setfill('0') << result->header.crc32c
         << std::dec << '\n';
  stream << "source: " << (result->used_backup ? "backup" : "primary") << '\n';

  std::size_t offset = 0;
  std::size_t index = 0;
  while (offset < result->body.size()) {
    TaggedRecordView record;
    if (!ReadTaggedRecord(result->body, &offset, &record)) {
      return util::Fail(error, "malformed_record_stream");
    }
    stream << "record[" << index << "].tag: " << record.tag << '\n';
    stream << "record[" << index << "].length: " << record.payload.size() << '\n';
    ++index;
  }

  AppendDecodedSummary(result->header.capability_flags, result->body, stream);
  *output = stream.str();
  return true;
}

}
