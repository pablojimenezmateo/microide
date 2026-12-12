#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "workspace/StatusTone.h"
#include "workspace/registries/MenuId.h"

namespace microide::workspace {

enum class StatusBarSegmentId : std::uint8_t {
  Branch = 0,
  StartupMode,
  Worktrees,
  Language,
  Indent,
  Encoding,
  LineEnding,
  LineColumn,
  Problems,
  Lsp,
  Remote,
  Message,
  Count,
};

constexpr std::string_view StatusBarSegmentName(StatusBarSegmentId id) {
  switch (id) {
    case StatusBarSegmentId::StartupMode: return "startup-mode";
    case StatusBarSegmentId::Branch: return "branch";
    case StatusBarSegmentId::Worktrees: return "worktrees";
    case StatusBarSegmentId::Language: return "language";
    case StatusBarSegmentId::Indent: return "indent";
    case StatusBarSegmentId::Encoding: return "encoding";
    case StatusBarSegmentId::LineEnding: return "line-ending";
    case StatusBarSegmentId::LineColumn: return "line-column";
    case StatusBarSegmentId::Problems: return "problems";
    case StatusBarSegmentId::Lsp: return "lsp";
    case StatusBarSegmentId::Remote: return "remote";
    case StatusBarSegmentId::Message: return "message";
    case StatusBarSegmentId::Count: break;
  }
  return "unknown";
}

enum class StatusGlyph : std::uint8_t { None, Host, Branch, Error, Warning };

inline constexpr std::size_t kMaxStatusRuns = 2;

template <typename Text>
struct BasicStatusRun {
  StatusGlyph glyph = StatusGlyph::None;
  StatusTone tone = StatusTone::Default;
  Text text;

  bool operator==(const BasicStatusRun&) const = default;
};

using StatusRun = BasicStatusRun<std::string>;
using StatusRunView = BasicStatusRun<std::string_view>;

struct StatusBarSegmentValue {
  std::string text;
  std::string tooltip;
  std::string command;
  std::string command_arg;
  MenuId menu = MenuId::None;
  bool visible = false;
  StatusTone tone = StatusTone::Default;
  bool dirty = false;
  std::array<StatusRun, kMaxStatusRuns> runs{};
  std::uint8_t run_count = 0;

  bool clickable() const { return !command.empty() || menu != MenuId::None; }
  bool PaintsLike(const StatusBarSegmentValue& other) const {
    return text == other.text && visible == other.visible && tone == other.tone && dirty == other.dirty && run_count == other.run_count && runs == other.runs;
  }
};

class StatusBarService {
 public:
  StatusBarService() = default;

  bool SetSegment(StatusBarSegmentId id, StatusBarSegmentValue value) {
    StatusBarSegmentValue& slot = segments_[static_cast<std::size_t>(id)];
    const bool painted = !slot.PaintsLike(value);
    slot = std::move(value);
    return painted;
  }

  struct StatusBarSegmentUpdate {
    std::string_view text;
    std::string_view tooltip;
    std::string_view command;
    std::string_view command_arg;
    MenuId menu = MenuId::None;
    bool visible = false;
    StatusTone tone = StatusTone::Default;
    bool dirty = false;
    std::array<StatusRunView, kMaxStatusRuns> runs{};
    std::uint8_t run_count = 0;
  };

  void SetSegment(StatusBarSegmentId id, const StatusBarSegmentUpdate& update) {
    StatusBarSegmentValue& slot = segments_[static_cast<std::size_t>(id)];
    slot.text.assign(update.text);
    slot.tooltip.assign(update.tooltip);
    slot.command.assign(update.command);
    slot.command_arg.assign(update.command_arg);
    slot.menu = update.menu;
    slot.visible = update.visible;
    slot.tone = update.tone;
    slot.dirty = update.dirty;
    slot.run_count = update.run_count;
    for (std::size_t i = 0; i < kMaxStatusRuns; ++i) {
      slot.runs[i].glyph = update.runs[i].glyph;
      slot.runs[i].tone = update.runs[i].tone;
      slot.runs[i].text.assign(update.runs[i].text);
    }
  }
  void ClearSegment(StatusBarSegmentId id) { SetSegment(id, StatusBarSegmentUpdate{}); }
  const StatusBarSegmentValue& Segment(StatusBarSegmentId id) const {
    return segments_[static_cast<std::size_t>(id)];
  }

  const std::array<StatusBarSegmentValue, static_cast<std::size_t>(StatusBarSegmentId::Count)>&
  Snapshot() const {
    return segments_;
  }

 private:
  std::array<StatusBarSegmentValue, static_cast<std::size_t>(StatusBarSegmentId::Count)>
      segments_{};
};

inline std::string_view ShownBranch(const StatusBarService& status_bar) {
  const StatusBarSegmentValue& branch = status_bar.Segment(StatusBarSegmentId::Branch);
  return branch.visible && branch.run_count > 0 ? std::string_view(branch.runs[0].text) : std::string_view{};
}

}
