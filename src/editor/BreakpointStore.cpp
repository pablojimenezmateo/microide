#include "editor/BreakpointStore.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <utility>

#include "editor/EditTypes.h"
#include "editor/ReloadLineMap.h"
#include "util/PathMatch.h"

namespace microide::editor {

namespace {

void KeepOneBreakpointPerLine(std::vector<Breakpoint>& breakpoints) {
  std::stable_sort(breakpoints.begin(), breakpoints.end(),
                   [](const Breakpoint& a, const Breakpoint& b) { return a.line < b.line; });
  breakpoints.erase(std::unique(breakpoints.begin(), breakpoints.end(),
                                [](const Breakpoint& a, const Breakpoint& b) { return a.line == b.line; }),
                    breakpoints.end());
}

template <typename NextLine, typename YieldsItsLine>
bool MoveLines(std::vector<Breakpoint>& breakpoints, const NextLine& next_line, const YieldsItsLine& yields_its_line) {
  std::stable_partition(breakpoints.begin(), breakpoints.end(),
                        [&](const Breakpoint& breakpoint) { return !yields_its_line(breakpoint.line); });
  bool changed = false;
  for (Breakpoint& breakpoint : breakpoints) {
    const std::size_t next = next_line(breakpoint.line);
    changed = changed || next != breakpoint.line;
    breakpoint.line = next;
  }
  if (!changed) {
    return false;
  }
  KeepOneBreakpointPerLine(breakpoints);
  return true;
}

template <typename Breakpoints>
auto LowerBoundLine(Breakpoints& breakpoints, std::size_t line) {
  return std::lower_bound(breakpoints.begin(), breakpoints.end(), line,
                          [](const Breakpoint& bp, std::size_t value) { return bp.line < value; });
}

template <typename Breakpoints>
auto FindLine(Breakpoints& breakpoints, std::size_t line) {
  const auto it = LowerBoundLine(breakpoints, line);
  return it != breakpoints.end() && it->line == line ? it : breakpoints.end();
}

}

std::string BreakpointStore::PathKey(const std::filesystem::path& path) {
  std::string scratch;
  const std::string_view key = PathKeyView(path, scratch);
  return scratch.empty() ? std::string(key) : std::move(scratch);
}

std::string_view BreakpointStore::PathKeyView(const std::filesystem::path& path,
                                              std::string& scratch) {
  if (path.empty()) {
    return {};
  }
  if (!util::PathTextNeedsNormalizing(path.native())) {
    return path.native();
  }
  scratch = path.lexically_normal().generic_string();
  return scratch;
}

std::vector<Breakpoint>* BreakpointStore::MutableForKey(const std::string& key) {
  const auto it = by_path_.find(key);
  return it == by_path_.end() ? nullptr : &it->second.breakpoints;
}

std::vector<Breakpoint>* BreakpointStore::EnsureFileEntry(const std::filesystem::path& path,
                                                          std::string* key_out) {
  const std::filesystem::path normalized = path.lexically_normal();
  std::string key = PathKey(normalized);
  if (key.empty()) {
    return nullptr;
  }
  FileBreakpoints& entry = by_path_[key];
  if (entry.path.empty()) {
    entry.path = normalized;
  }
  if (key_out != nullptr) {
    *key_out = std::move(key);
  }
  return &entry.breakpoints;
}

bool BreakpointStore::Toggle(const std::filesystem::path& path, std::size_t line) {
  std::string key;
  std::vector<Breakpoint>* const breakpoints = EnsureFileEntry(path, &key);
  if (breakpoints == nullptr) {
    return false;
  }
  const auto it = LowerBoundLine(*breakpoints, line);
  if (it != breakpoints->end() && it->line == line) {
    breakpoints->erase(it);
    if (breakpoints->empty()) {
      by_path_.erase(key);
    }
    revision_.Bump();
    return false;
  }
  breakpoints->insert(it, MakeBreakpoint(line));
  revision_.Bump();
  return true;
}

void BreakpointStore::Set(const std::filesystem::path& path, std::size_t line, bool enabled) {
  std::vector<Breakpoint>* const breakpoints = EnsureFileEntry(path, nullptr);
  if (breakpoints == nullptr) {
    return;
  }
  const auto it = LowerBoundLine(*breakpoints, line);
  if (it != breakpoints->end() && it->line == line) {
    if (it->enabled != enabled) {
      it->enabled = enabled;
      revision_.Bump();
    }
    return;
  }
  breakpoints->insert(it, MakeBreakpoint(line))->enabled = enabled;
  revision_.Bump();
}

bool BreakpointStore::ToggleEnabled(const std::filesystem::path& path, std::size_t line) {
  std::vector<Breakpoint>* breakpoints = MutableForKey(PathKey(path));
  if (breakpoints == nullptr) {
    return false;
  }
  const auto it = FindLine(*breakpoints, line);
  if (it == breakpoints->end()) {
    return false;
  }
  it->enabled = !it->enabled;
  revision_.Bump();
  return true;
}

Breakpoint* BreakpointStore::MutableBreakpoint(const std::filesystem::path& path,
                                               std::size_t line) {
  std::vector<Breakpoint>* const breakpoints = EnsureFileEntry(path, nullptr);
  if (breakpoints == nullptr) {
    return nullptr;
  }
  const auto it = LowerBoundLine(*breakpoints, line);
  if (it != breakpoints->end() && it->line == line) {
    return &(*it);
  }
  return &(*breakpoints->insert(it, MakeBreakpoint(line)));
}

void BreakpointStore::SetOptionalField(const std::filesystem::path& path, std::size_t line,
                                       std::optional<std::string> Breakpoint::*field,
                                       std::optional<std::string> value) {
  if (!value.has_value() && !HasBreakpoint(path, line)) {
    return;
  }
  Breakpoint* bp = MutableBreakpoint(path, line);
  if (bp == nullptr || bp->*field == value) {
    return;
  }
  bp->*field = std::move(value);
  revision_.Bump();
}

void BreakpointStore::SetCondition(const std::filesystem::path& path, std::size_t line,
                                   std::optional<std::string> condition) {
  SetOptionalField(path, line, &Breakpoint::condition, std::move(condition));
}

void BreakpointStore::SetHitCondition(const std::filesystem::path& path, std::size_t line,
                                      std::optional<std::string> hit_condition) {
  SetOptionalField(path, line, &Breakpoint::hit_condition, std::move(hit_condition));
}

void BreakpointStore::SetLogMessage(const std::filesystem::path& path, std::size_t line,
                                    std::optional<std::string> log_message) {
  SetOptionalField(path, line, &Breakpoint::log_message, std::move(log_message));
}

void BreakpointStore::Remove(const std::filesystem::path& path, std::size_t line) {
  const std::string key = PathKey(path);
  std::vector<Breakpoint>* breakpoints = MutableForKey(key);
  if (breakpoints == nullptr) {
    return;
  }
  const auto it = FindLine(*breakpoints, line);
  if (it == breakpoints->end()) {
    return;
  }
  breakpoints->erase(it);
  if (breakpoints->empty()) {
    by_path_.erase(key);
  }
  revision_.Bump();
}

void BreakpointStore::ClearFile(const std::filesystem::path& path) {
  if (by_path_.erase(PathKey(path)) > 0) {
    revision_.Bump();
  }
}

void BreakpointStore::Clear() {
  if (by_path_.empty()) {
    return;
  }
  by_path_.clear();
  revision_.Bump();
}

bool BreakpointStore::HasBreakpoint(const std::filesystem::path& path, std::size_t line) const {
  return FindAt(path, line) != nullptr;
}

const Breakpoint* BreakpointStore::FindAt(const std::filesystem::path& path,
                                          std::size_t line) const {
  const auto it = by_path_.find(PathKey(path));
  if (it == by_path_.end()) {
    return nullptr;
  }
  const auto& breakpoints = it->second.breakpoints;
  const auto found = FindLine(breakpoints, line);
  return found == breakpoints.end() ? nullptr : &*found;
}

const std::vector<Breakpoint>* BreakpointStore::FindByPath(
    const std::filesystem::path& path) const {
  return FindByPathKey(PathKey(path));
}

const std::vector<Breakpoint>* BreakpointStore::FindByPathKey(std::string_view path_key) const {
  const auto it = by_path_.find(path_key);
  return it == by_path_.end() ? nullptr : &it->second.breakpoints;
}

std::vector<BreakpointStore::FileBreakpoints> BreakpointStore::SnapshotAll() const {
  std::vector<FileBreakpoints> files;
  files.reserve(by_path_.size());
  for (const auto& [key, entry] : by_path_) {
    files.push_back(FileBreakpoints{.path = entry.path, .breakpoints = entry.breakpoints});
  }
  std::sort(files.begin(), files.end(), [](const FileBreakpoints& lhs, const FileBreakpoints& rhs) {
    return lhs.path.native() < rhs.path.native();
  });
  return files;
}

void BreakpointStore::FillSortedFileViews(std::vector<FileBreakpointsView>* out) const {
  if (out == nullptr) {
    return;
  }
  out->clear();
  out->reserve(by_path_.size());
  for (const auto& [key, entry] : by_path_) {
    out->push_back(FileBreakpointsView{.path = &entry.path, .breakpoints = entry.breakpoints});
  }
  std::sort(out->begin(), out->end(),
            [](const FileBreakpointsView& lhs, const FileBreakpointsView& rhs) {
              return lhs.path->native() < rhs.path->native();
            });
}

void BreakpointStore::ApplyVerification(int session_id, const std::filesystem::path& path,
                                        const std::vector<VerifiedBreakpoint>& results) {
  std::vector<Breakpoint>* breakpoints = MutableForKey(PathKey(path));
  if (breakpoints == nullptr) {
    return;
  }
  for (const VerifiedBreakpoint& result : results) {
    if (result.line <= 0) {
      continue;
    }
    const std::size_t line = static_cast<std::size_t>(result.line - 1);
    const auto it = FindLine(*breakpoints, line);
    if (it == breakpoints->end()) {
      continue;
    }
    it->answers.Put(
        {.session_id = session_id, .id = result.id, .verified = result.verified, .message = result.message});
  }
  revision_.Bump();
}

void BreakpointStore::ApplyBreakpointEvent(int session_id, const std::filesystem::path& path,
                                           const VerifiedBreakpoint& result) {
  auto apply_in = [session_id, &result](std::vector<Breakpoint>& breakpoints) -> bool {
    Breakpoint* target = nullptr;
    if (result.id != 0) {
      const auto it = std::find_if(breakpoints.begin(), breakpoints.end(),
                                   [&](const Breakpoint& bp) {
                                     return bp.answers.IdFrom(session_id) == result.id;
                                   });
      if (it != breakpoints.end()) {
        target = &(*it);
      }
    }
    if (target == nullptr && result.line > 0) {
      const std::size_t line = static_cast<std::size_t>(result.line - 1);
      const auto it = std::find_if(breakpoints.begin(), breakpoints.end(),
                                   [&](const Breakpoint& bp) {
                                     return bp.line == line && bp.answers.IdFrom(session_id) == 0;
                                   });
      if (it != breakpoints.end()) {
        target = &(*it);
      }
    }
    if (target == nullptr) {
      return false;
    }
    const int id = result.id != 0 ? result.id : target->answers.IdFrom(session_id);
    target->answers.Put(
        {.session_id = session_id, .id = id, .verified = result.verified, .message = result.message});
    return true;
  };

  bool changed = false;
  if (!path.empty()) {
    if (std::vector<Breakpoint>* breakpoints = MutableForKey(PathKey(path));
        breakpoints != nullptr) {
      changed = apply_in(*breakpoints);
    }
  } else {
    for (auto& [key, entry] : by_path_) {
      if (apply_in(entry.breakpoints)) {
        changed = true;
        break;
      }
    }
  }
  if (changed) {
    revision_.Bump();
  }
}

void BreakpointStore::ForgetSession(int session_id) {
  bool changed = false;
  for (auto& [key, entry] : by_path_) {
    for (Breakpoint& bp : entry.breakpoints) {
      changed = bp.answers.Forget(session_id) || changed;
    }
  }
  if (changed) {
    revision_.Bump();
  }
}

bool BreakpointStore::ShiftForAppliedEdit(const std::filesystem::path& path,
                                          const AppliedEdit& edit) {
  return ShiftForLineMove(path, LineMoveOf(edit));
}

bool BreakpointStore::ShiftForLineMove(const std::filesystem::path& path, const AppliedLineMove& move) {
  std::string key_scratch;
  const auto entry_it = by_path_.find(PathKeyView(path, key_scratch));
  if (entry_it == by_path_.end() || entry_it->second.breakpoints.empty() || move.MovesNoLine()) {
    return false;
  }
  const std::size_t s = move.first_line;
  const std::size_t e = move.last_line;
  const std::size_t new_end_line = move.new_last_line;
  const std::ptrdiff_t delta =
      static_cast<std::ptrdiff_t>(new_end_line) - static_cast<std::ptrdiff_t>(e);

  const auto line_text_is_removed = [&](std::size_t line) {
    return line < e && (line > s || (line == s && move.empties_first_line));
  };
  if (!MoveLines(
          entry_it->second.breakpoints,
          [&](std::size_t line) {
            if (line < s || (line == s && !move.pushes_first_line_down)) {
              return line;
            }
            if (line > e) {
              const std::ptrdiff_t shifted = static_cast<std::ptrdiff_t>(line) + delta;
              return shifted < 0 ? std::size_t{0} : static_cast<std::size_t>(shifted);
            }
            return line == e ? new_end_line : std::min(line, new_end_line);
          },
          line_text_is_removed)) {
    return false;
  }
  revision_.Bump();
  return true;
}

bool BreakpointStore::FollowReload(const std::filesystem::path& path, const ReloadLineMap& lines) {
  std::string key_scratch;
  const auto entry_it = by_path_.find(PathKeyView(path, key_scratch));
  if (entry_it == by_path_.end() ||
      !MoveLines(entry_it->second.breakpoints, [&](std::size_t line) { return lines.Map(line); },
                 [](std::size_t) { return false; })) {
    return false;
  }
  revision_.Bump();
  return true;
}

std::vector<std::filesystem::path> BreakpointStore::RetargetPathPrefix(
    const std::filesystem::path& old_prefix, const std::filesystem::path& new_prefix) {
  const std::filesystem::path from = old_prefix.lexically_normal();
  const std::filesystem::path to = new_prefix.lexically_normal();
  std::vector<std::filesystem::path> changed;
  if (from.empty() || to.empty() || from == to) {
    return changed;
  }
  std::vector<FileBreakpoints> moved;
  for (auto it = by_path_.begin(); it != by_path_.end();) {
    if (!util::PathEqualsOrWithin(it->second.path, from)) {
      ++it;
      continue;
    }
    changed.push_back(it->second.path);
    moved.push_back(std::move(it->second));
    it = by_path_.erase(it);
  }
  for (FileBreakpoints& file : moved) {
    file.path = util::ReplacePathPrefix(file.path, from, to);
    changed.push_back(file.path);
    by_path_.insert_or_assign(PathKey(file.path), std::move(file));
  }
  if (!changed.empty()) {
    revision_.Bump();
  }
  return changed;
}

void BreakpointStore::ReplaceAll(std::vector<FileBreakpoints> files) {
  by_path_.clear();
  for (auto& file : files) {
    if (file.breakpoints.empty()) {
      continue;
    }
    std::vector<Breakpoint>* const breakpoints = EnsureFileEntry(file.path, nullptr);
    if (breakpoints == nullptr) {
      continue;
    }
    for (Breakpoint& bp : file.breakpoints) {
      bp.answers = {};
      bp.id = ++last_id_;
    }
    std::ranges::move(file.breakpoints, std::back_inserter(*breakpoints));
    KeepOneBreakpointPerLine(*breakpoints);
  }
  revision_.Bump();
}

}
