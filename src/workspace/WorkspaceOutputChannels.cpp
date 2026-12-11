#include "workspace/WorkspaceOutputChannels.h"

#include <algorithm>
#include <filesystem>
#include <string_view>
#include <utility>

#include "util/Parse.h"
#include "workspace/WorkspaceOutputReference.h"

namespace microide::workspace {

namespace {
constexpr std::size_t kMaxChannelEntries = 100000;

constexpr std::size_t kMaxChannelLineBytes = 1u << 20;
constexpr std::size_t kMaxChannelRetainedBytes = 16u << 20;

void TruncateOutputLine(std::string& line) {
  if (line.size() <= kMaxChannelLineBytes) {
    return;
  }
  static constexpr std::string_view kSuffix = "\xE2\x80\xA6 [truncated]";
  line.resize(kMaxChannelLineBytes - kSuffix.size());
  line.append(kSuffix);
}
}

std::optional<OutputReference> ParseOutputReference(std::string_view text) {
  const std::size_t column_delimiter = text.rfind(':');
  if (column_delimiter == std::string_view::npos || column_delimiter == 0) {
    return std::nullopt;
  }
  const std::size_t line_delimiter = text.rfind(':', column_delimiter - 1);
  if (line_delimiter == std::string_view::npos || line_delimiter == 0) {
    return std::nullopt;
  }

  const std::string_view path_text = text.substr(0, line_delimiter);
  const std::string_view line_text =
      text.substr(line_delimiter + 1, column_delimiter - line_delimiter - 1);
  const std::string_view column_text = text.substr(column_delimiter + 1);
  const auto parsed_line = util::ParseSize(line_text);
  const auto parsed_column = util::ParseSize(column_text);
  if (path_text.empty() || !parsed_line.has_value() || !parsed_column.has_value() ||
      *parsed_line == 0 || *parsed_column == 0) {
    return std::nullopt;
  }
  return OutputReference{
      .path = std::filesystem::path(path_text),
      .line = *parsed_line,
      .column = *parsed_column,
  };
}

namespace {

bool ParseOutputContextSnippet(std::string_view text,
                               std::string_view* prefix,
                               std::string_view* code) {
  if (prefix == nullptr || code == nullptr || text.size() < 6) {
    return false;
  }
  if (!(text.starts_with(" > ") || text.starts_with("   "))) {
    return false;
  }
  const std::size_t divider = text.find(kContextSnippetGutterRule);
  if (divider == std::string_view::npos) {
    return false;
  }
  const std::size_t code_start = divider + kContextSnippetGutterRule.size();
  *prefix = text.substr(0, code_start);
  *code = text.substr(code_start);
  return true;
}

WorkspaceOutputChannels::ParsedEntry BuildParsedEntry(
    std::string_view line,
    std::optional<std::filesystem::path>* current_reference_path) {
  WorkspaceOutputChannels::ParsedEntry parsed;
  if (line.empty()) {
    if (current_reference_path != nullptr) {
      current_reference_path->reset();
    }
    return parsed;
  }

  if (const auto reference = ParseOutputReference(line); reference.has_value()) {
    parsed.kind = WorkspaceOutputChannels::ParsedEntry::Kind::ReferencePath;
    parsed.reference_path = reference->path;
    if (current_reference_path != nullptr) {
      *current_reference_path = parsed.reference_path;
    }
    return parsed;
  }

  std::string_view prefix;
  std::string_view code;
  if (current_reference_path != nullptr && current_reference_path->has_value() &&
      ParseOutputContextSnippet(line, &prefix, &code)) {
    parsed.kind = WorkspaceOutputChannels::ParsedEntry::Kind::ContextSnippet;
    parsed.reference_path = **current_reference_path;
    parsed.prefix = std::string(prefix);
    parsed.code = std::string(code);
  }
  return parsed;
}

std::size_t ParsedEntryOwnedBytes(const WorkspaceOutputChannels::ParsedEntry& parsed) {
  return parsed.prefix.size() + parsed.code.size();
}

}

void WorkspaceOutputChannels::TouchChannel(Channel& channel) {
  channel.last_touch = ++touch_counter_;
}

void WorkspaceOutputChannels::EvictLeastRecentlyUsedChannelIfNeeded(std::string_view keep_id) {
  if (channels_.size() <= kMaxOutputChannels) {
    return;
  }
  auto victim = channels_.end();
  for (auto it = channels_.begin(); it != channels_.end(); ++it) {
    if (it->first == keep_id) {
      continue;
    }
    if (victim == channels_.end() || it->second.last_touch < victim->second.last_touch) {
      victim = it;
    }
  }
  if (victim != channels_.end()) {
    channels_.erase(victim);
    ++evicted_channel_count_;
    MarkDirty();
  }
}

void WorkspaceOutputChannels::EnsureChannel(std::string_view id, std::string_view label) {
  if (id.empty()) {
    return;
  }

  Channel channel;
  channel.label = std::string(label);
  auto [it, inserted] = channels_.try_emplace(std::string(id), std::move(channel));
  TouchChannel(it->second);
  if (inserted) {
    MarkDirty();
    EvictLeastRecentlyUsedChannelIfNeeded(id);
  } else if (it->second.label != label) {
    it->second.label = std::string(label);
    MarkDirty();
  }
}

WorkspaceOutputChannels::Channel& WorkspaceOutputChannels::TouchedChannel(std::string_view id,
                                                                          std::string_view label) {
  EnsureChannel(id, label);
  return channels_.find(id)->second;
}

void WorkspaceOutputChannels::AppendLine(std::string_view id, std::string_view label, std::string line) {
  if (id.empty()) {
    return;
  }
  Channel& channel = TouchedChannel(id, label);
  CloseTail(channel);
  PushEntry(channel, std::move(line));
  CloseTail(channel);
  TrimToBudget(channel);
}

void WorkspaceOutputChannels::AppendStream(std::string_view id, std::string_view label, std::string_view stream,
                                           std::string_view text) {
  if (id.empty() || text.empty()) {
    return;
  }
  Channel& channel = TouchedChannel(id, label);
  if (channel.tail_stream != stream) {
    CloseTail(channel);
    channel.tail_stream = std::string(stream);
  }
  AppendPieces(channel, text);
}

void WorkspaceOutputChannels::AppendMessage(std::string_view id, std::string_view label, std::string_view text) {
  if (id.empty() || text.empty()) {
    return;
  }
  Channel& channel = TouchedChannel(id, label);
  CloseTail(channel);
  AppendPieces(channel, text);
  CloseTail(channel);
}

void WorkspaceOutputChannels::AppendPieces(Channel& channel, std::string_view text) {
  while (!text.empty()) {
    const std::size_t newline = text.find('\n');
    const std::string_view piece = text.substr(0, newline);
    if (channel.tail_open && !channel.entries.empty()) {
      ExtendTail(channel, piece);
    } else {
      PushEntry(channel, std::string(piece));
    }
    TrimToBudget(channel);
    if (newline == std::string_view::npos) {
      break;
    }
    CloseTail(channel);
    text.remove_prefix(newline + 1);
  }
}

void WorkspaceOutputChannels::PushEntry(Channel& channel, std::string line) {
  TruncateOutputLine(line);
  channel.retained_bytes += line.size();
  if (channel.entries.empty()) {
    channel.first_serial = next_entry_serial_;
  }
  channel.parsed_entries.emplace_back();
  channel.entries.push_back(std::move(line));
  channel.tail_open = true;
  next_entry_serial_ = std::max(next_entry_serial_, channel.first_serial + channel.entries.size());
}

void WorkspaceOutputChannels::ExtendTail(Channel& channel, std::string_view text) {
  std::string& tail = channel.entries.back();
  const std::size_t before = tail.size();
  tail.append(text.substr(0, kMaxChannelLineBytes + 1 - std::min(before, kMaxChannelLineBytes)));
  TruncateOutputLine(tail);
  channel.retained_bytes = channel.retained_bytes - before + tail.size();
}

void WorkspaceOutputChannels::CloseTail(Channel& channel) {
  if (!channel.tail_open) {
    return;
  }
  channel.tail_open = false;
  if (channel.entries.empty()) {
    return;
  }
  std::string& tail = channel.entries.back();
  if (tail.ends_with('\r')) {
    tail.pop_back();
    --channel.retained_bytes;
  }
  ParsedEntry& parsed = channel.parsed_entries.back();
  parsed = BuildParsedEntry(tail, &channel.current_reference_path);
  channel.retained_bytes += ParsedEntryOwnedBytes(parsed);
}

void WorkspaceOutputChannels::TrimToBudget(Channel& channel) {
  const std::size_t entry_high_watermark = kMaxChannelEntries + kMaxChannelEntries / 4;
  const std::size_t byte_high_watermark =
      kMaxChannelRetainedBytes + kMaxChannelRetainedBytes / 4;
  if (channel.entries.size() <= entry_high_watermark && channel.retained_bytes <= byte_high_watermark) {
    return;
  }
  std::size_t drop = channel.entries.size() > kMaxChannelEntries
                         ? channel.entries.size() - kMaxChannelEntries
                         : 0;
  std::size_t projected_bytes = channel.retained_bytes;
  for (std::size_t i = 0; i < drop; ++i) {
    projected_bytes -= channel.entries[i].size() + ParsedEntryOwnedBytes(channel.parsed_entries[i]);
  }
  while (drop < channel.entries.size() &&
         projected_bytes > kMaxChannelRetainedBytes) {
    projected_bytes -=
        channel.entries[drop].size() + ParsedEntryOwnedBytes(channel.parsed_entries[drop]);
    ++drop;
  }
  channel.retained_bytes = projected_bytes;
  channel.entries.erase(channel.entries.begin(),
                        channel.entries.begin() + static_cast<std::ptrdiff_t>(drop));
  channel.parsed_entries.erase(channel.parsed_entries.begin(),
                               channel.parsed_entries.begin() + static_cast<std::ptrdiff_t>(drop));
  channel.first_serial += drop;
  if (channel.entries.empty()) {
    channel.tail_open = false;
  }
}

const std::vector<WorkspaceOutputChannels::ChannelInfo>& WorkspaceOutputChannels::Channels() const {
  if (!channel_infos_dirty_) {
    return channel_infos_;
  }

  channel_infos_.clear();
  channel_infos_.reserve(channels_.size());
  for (const auto& [id, channel] : channels_) {
    channel_infos_.push_back(ChannelInfo{
        .id = id,
        .label = channel.label,
    });
  }
  channel_infos_dirty_ = false;
  return channel_infos_;
}

const std::vector<std::string>* WorkspaceOutputChannels::Entries(std::string_view id) const {
  const auto it = channels_.find(id);
  return it == channels_.end() ? nullptr : &it->second.entries;
}

std::uint64_t WorkspaceOutputChannels::FirstEntrySerial(std::string_view id) const {
  const auto it = channels_.find(id);
  return it == channels_.end() ? 0 : it->second.first_serial;
}

std::size_t WorkspaceOutputChannels::RetainedBytes(std::string_view id) const {
  const auto it = channels_.find(id);
  return it == channels_.end() ? 0 : it->second.retained_bytes;
}

const WorkspaceOutputChannels::ParsedEntry* WorkspaceOutputChannels::ParsedEntryAt(
    std::string_view id,
    std::size_t index) const {
  const auto it = channels_.find(id);
  if (it == channels_.end() || index >= it->second.parsed_entries.size()) {
    return nullptr;
  }
  return &it->second.parsed_entries[index];
}

const std::filesystem::path& WorkspaceOutputChannels::ResolvedReferencePath(
    std::string_view id,
    std::size_t index,
    const std::filesystem::path& project_root) const {
  static const std::filesystem::path kEmpty;
  const auto it = channels_.find(id);
  if (it == channels_.end() || index >= it->second.parsed_entries.size()) {
    return kEmpty;
  }
  ParsedEntry& parsed = const_cast<ParsedEntry&>(it->second.parsed_entries[index]);
  if (!parsed.resolved_reference_valid || parsed.resolved_for_root != project_root) {
    std::filesystem::path resolved = parsed.reference_path;
    if (resolved.is_relative() && !project_root.empty()) {
      resolved = project_root / resolved;
    }
    parsed.resolved_reference_path = resolved.lexically_normal();
    parsed.resolved_for_root = project_root;
    parsed.resolved_reference_valid = true;
  }
  return parsed.resolved_reference_path;
}

const editor::HighlightedLine* WorkspaceOutputChannels::HighlightedContextSnippet(
    std::string_view id,
    std::size_t index,
    const std::filesystem::path& resolved_path) const {
  const auto it = channels_.find(id);
  if (it == channels_.end() || index >= it->second.parsed_entries.size()) {
    return nullptr;
  }
  ParsedEntry& parsed = const_cast<ParsedEntry&>(it->second.parsed_entries[index]);
  if (parsed.kind != ParsedEntry::Kind::ContextSnippet) {
    return nullptr;
  }
  if (!parsed.highlighted_code.has_value() || parsed.highlighted_path != resolved_path) {
    parsed.highlighted_path = resolved_path;
    parsed.highlighted_code =
        editor::runtime_syntax::HighlightLine(parsed.code, resolved_path, {}, parsed.code);
  }
  return &*parsed.highlighted_code;
}

void WorkspaceOutputChannels::Clear(std::string_view id) {
  const auto it = channels_.find(id);
  if (it == channels_.end()) {
    return;
  }
  it->second.entries.clear();
  it->second.parsed_entries.clear();
  it->second.retained_bytes = 0;
  it->second.tail_open = false;
  it->second.current_reference_path.reset();
}

void WorkspaceOutputChannels::RemoveChannel(std::string_view id) {
  const auto it = channels_.find(id);
  if (it == channels_.end()) {
    return;
  }
  channels_.erase(it);
  MarkDirty();
}

void WorkspaceOutputChannels::MarkDirty() {
  channel_infos_dirty_ = true;
}

}
