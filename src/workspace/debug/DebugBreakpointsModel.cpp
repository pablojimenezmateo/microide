#include "workspace/debug/DebugBreakpointsModel.h"

#include <algorithm>
#include <string_view>
#include <utility>

#include "workspace/WorkspaceUiText.h"

namespace microide::workspace {

namespace {

bool UnverifiedReasonIsFailure(std::string_view reason) {
  return reason != "pending";
}

}


namespace {

bool Contains(const std::vector<std::string>& ids, const std::string& id) {
  return std::find(ids.begin(), ids.end(), id) != ids.end();
}

bool ShowsTheSameThing(const DebugBreakpointRowView& a, const DebugBreakpointRowView& b) {
  return a.kind == b.kind && a.breakpoint_id == b.breakpoint_id && a.function_name == b.function_name &&
         a.filter_id == b.filter_id && (a.kind != DebugBreakpointRowView::Kind::Header || a.display == b.display);
}

}

void DebugBreakpointsModel::SetEnabledFilterIds(std::vector<std::string> ids, bool seeded) {
  enabled_filter_ids_ = std::move(ids);
  seeded_ = seeded;
}

bool DebugBreakpointsModel::SetAdvertisedFilters(
    const std::vector<dap_protocol::DapExceptionFilter>& filters) {
  advertised_ = filters;
  if (seeded_ || advertised_.empty()) {
    return false;
  }
  seeded_ = true;
  std::vector<std::string> defaults;
  for (const dap_protocol::DapExceptionFilter& filter : advertised_) {
    if (filter.default_enabled) {
      defaults.push_back(filter.filter);
    }
  }
  const bool changed = defaults != enabled_filter_ids_;
  enabled_filter_ids_ = std::move(defaults);
  return changed;
}

bool DebugBreakpointsModel::ToggleFilter(const std::string& filter_id) {
  const bool advertised =
      std::any_of(advertised_.begin(), advertised_.end(),
                  [&](const dap_protocol::DapExceptionFilter& f) { return f.filter == filter_id; });
  if (!advertised) {
    return false;
  }
  auto it = std::find(enabled_filter_ids_.begin(), enabled_filter_ids_.end(), filter_id);
  if (it != enabled_filter_ids_.end()) {
    enabled_filter_ids_.erase(it);
  } else {
    enabled_filter_ids_.push_back(filter_id);
  }
  return true;
}

bool DebugBreakpointsModel::IsEnabled(const std::string& filter_id) const {
  return Contains(enabled_filter_ids_, filter_id);
}

std::vector<std::string> DebugBreakpointsModel::EnabledAdvertisedIds() const {
  std::vector<std::string> ids;
  for (const dap_protocol::DapExceptionFilter& filter : advertised_) {
    if (Contains(enabled_filter_ids_, filter.filter)) {
      ids.push_back(filter.filter);
    }
  }
  return ids;
}

void DebugBreakpointsModel::SetFilterConditions(std::map<std::string, std::string> conditions) {
  filter_conditions_ = std::move(conditions);
}

bool DebugBreakpointsModel::SetFilterCondition(const std::string& filter_id,
                                               std::optional<std::string> condition) {
  const bool advertised =
      std::any_of(advertised_.begin(), advertised_.end(),
                  [&](const dap_protocol::DapExceptionFilter& f) { return f.filter == filter_id; });
  if (!advertised) {
    return false;
  }
  if (!condition || condition->empty()) {
    return filter_conditions_.erase(filter_id) > 0;
  }
  auto [it, inserted] = filter_conditions_.try_emplace(filter_id, *condition);
  if (!inserted) {
    if (it->second == *condition) {
      return false;
    }
    it->second = *condition;
  }
  return true;
}

std::vector<std::pair<std::string, std::string>> DebugBreakpointsModel::EnabledFilterOptions()
    const {
  std::vector<std::pair<std::string, std::string>> options;
  for (const dap_protocol::DapExceptionFilter& filter : advertised_) {
    if (!Contains(enabled_filter_ids_, filter.filter)) {
      continue;
    }
    const auto it = filter_conditions_.find(filter.filter);
    const std::string condition = it != filter_conditions_.end() ? it->second : std::string{};
    options.emplace_back(filter.filter, condition);
  }
  return options;
}

int DebugBreakpointsModel::RebuildFollowingRow(int row, const editor::BreakpointStore& breakpoints,
                                               const editor::FunctionBreakpointStore& function_breakpoints) {
  const bool on_a_row = row >= 0 && static_cast<std::size_t>(row) < rows_.size();
  const std::optional<DebugBreakpointRowView> followed =
      on_a_row ? std::optional(rows_[static_cast<std::size_t>(row)]) : std::nullopt;
  Rebuild(breakpoints, function_breakpoints);
  if (!followed.has_value()) {
    return row;
  }
  const auto same = std::ranges::find_if(
      rows_, [&followed](const DebugBreakpointRowView& candidate) { return ShowsTheSameThing(candidate, *followed); });
  return same != rows_.end() ? static_cast<int>(same - rows_.begin())
                             : std::clamp(row, 0, std::max(0, static_cast<int>(rows_.size()) - 1));
}

void DebugBreakpointsModel::Rebuild(
    const editor::BreakpointStore& breakpoints,
    const editor::FunctionBreakpointStore& function_breakpoints) {
  static const DebugBreakpointRowView kEmptyRow{};
  const auto append_why_unverified = [](DebugBreakpointRowView& row, const editor::AdapterAnswers& answers) {
    if (!answers.answered() || answers.verified()) {
      return;
    }
    const std::string_view reason = answers.message().empty() ? "unverified" : answers.message();
    row.failed = UnverifiedReasonIsFailure(reason);
    if (!row.secondary.empty()) {
      row.secondary += " — ";
    }
    row.secondary.append(reason);
  };
  std::size_t out = 0;
  const auto next_row = [&]() -> DebugBreakpointRowView& {
    if (out == rows_.size()) {
      rows_.emplace_back();
    }
    DebugBreakpointRowView& row = rows_[out++];
    std::filesystem::path retained = std::move(row.path);
    row = kEmptyRow;
    row.path = std::move(retained);
    return row;
  };
  const auto clear_path = [](DebugBreakpointRowView& row) { row.path.clear(); };

  if (!advertised_.empty()) {
    DebugBreakpointRowView& header = next_row();
    clear_path(header);
    header.kind = DebugBreakpointRowView::Kind::Header;
    header.display = "Exception Breakpoints";
    for (const dap_protocol::DapExceptionFilter& filter : advertised_) {
      DebugBreakpointRowView& row = next_row();
      clear_path(row);
      row.kind = DebugBreakpointRowView::Kind::ExceptionFilter;
      row.display = filter.label;
      row.filter_id = filter.filter;
      row.supports_condition = filter.supports_condition;
      row.enabled = Contains(enabled_filter_ids_, filter.filter);
      if (const auto it = filter_conditions_.find(filter.filter);
          it != filter_conditions_.end() && !it->second.empty()) {
        row.secondary = "when ";
        row.secondary += it->second;
      }
    }
  }

  const std::vector<editor::FunctionBreakpoint>& functions = function_breakpoints.All();
  if (!functions.empty()) {
    DebugBreakpointRowView& header = next_row();
    clear_path(header);
    header.kind = DebugBreakpointRowView::Kind::Header;
    header.display = "Function Breakpoints";
    for (std::size_t i = 0; i < functions.size(); ++i) {
      const editor::FunctionBreakpoint& fn = functions[i];
      DebugBreakpointRowView& row = next_row();
      clear_path(row);
      row.kind = DebugBreakpointRowView::Kind::FunctionBreakpoint;
      row.display = fn.name;
      row.function_name = fn.name;
      row.function_index = i;
      row.enabled = fn.enabled;
      if (fn.condition && !fn.condition->empty()) {
        row.secondary = "when ";
        row.secondary += *fn.condition;
      } else if (fn.hit_condition && !fn.hit_condition->empty()) {
        row.secondary = "hits ";
        row.secondary += *fn.hit_condition;
      }
      append_why_unverified(row, fn.answers);
    }
  }

  breakpoints.FillSortedFileViews(&file_views_scratch_);
  if (!file_views_scratch_.empty()) {
    DebugBreakpointRowView& header = next_row();
    clear_path(header);
    header.kind = DebugBreakpointRowView::Kind::Header;
    header.display = "Breakpoints";
    for (const editor::BreakpointStore::FileBreakpointsView& file : file_views_scratch_) {
      const std::string filename = file.path->filename().string();
      for (const editor::Breakpoint& breakpoint : file.breakpoints) {
        DebugBreakpointRowView& row = next_row();
        row.kind = DebugBreakpointRowView::Kind::Breakpoint;
        row.display = filename;
        row.display += ':';
        AppendUnsigned(row.display, breakpoint.line + 1);
        if (breakpoint.condition && !breakpoint.condition->empty()) {
          row.secondary = "when ";
          row.secondary += *breakpoint.condition;
        } else if (breakpoint.log_message && !breakpoint.log_message->empty()) {
          row.secondary = "log";
        } else if (breakpoint.hit_condition && !breakpoint.hit_condition->empty()) {
          row.secondary = "hits ";
          row.secondary += *breakpoint.hit_condition;
        }
        row.enabled = breakpoint.enabled;
        append_why_unverified(row, breakpoint.answers);
        if (row.path != *file.path) {
          row.path = *file.path;
        }
        row.line = breakpoint.line;
        row.breakpoint_id = breakpoint.id;
      }
    }
  }
  rows_.resize(out);
}

}
