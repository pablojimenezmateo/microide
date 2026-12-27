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

const ExceptionFilterChoice& DebugBreakpointsModel::ChoiceOf(std::string_view adapter) const {
  static const ExceptionFilterChoice kUnset;
  const auto choice = choices_.find(adapter);
  return choice != choices_.end() ? choice->second : kUnset;
}

bool DebugBreakpointsModel::Advertises(const std::string& filter_id) const {
  return std::ranges::any_of(advertised_,
                             [&](const dap_protocol::DapExceptionFilter& f) { return f.filter == filter_id; });
}

bool DebugBreakpointsModel::SetAdvertisedFilters(std::string_view adapter,
                                                 const std::vector<dap_protocol::DapExceptionFilter>& filters) {
  advertised_ = filters;
  shown_adapter_ = adapter;
  if (advertised_.empty() || ChoiceOf(adapter).seeded) {
    return false;
  }
  ExceptionFilterChoice& choice = choices_[shown_adapter_];
  choice.seeded = true;
  std::vector<std::string> defaults;
  for (const dap_protocol::DapExceptionFilter& filter : advertised_) {
    if (filter.default_enabled) {
      defaults.push_back(filter.filter);
    }
  }
  const bool changed = defaults != choice.enabled;
  choice.enabled = std::move(defaults);
  return changed;
}

bool DebugBreakpointsModel::ToggleFilter(const std::string& filter_id) {
  if (!Advertises(filter_id)) {
    return false;
  }
  std::vector<std::string>& enabled = choices_[shown_adapter_].enabled;
  if (std::erase(enabled, filter_id) == 0) {
    enabled.push_back(filter_id);
  }
  return true;
}

bool DebugBreakpointsModel::IsEnabled(const std::string& filter_id) const {
  return Contains(ChoiceOf(shown_adapter_).enabled, filter_id);
}

bool DebugBreakpointsModel::SetFilterCondition(const std::string& filter_id,
                                               std::optional<std::string> condition) {
  if (!Advertises(filter_id)) {
    return false;
  }
  if (!condition || condition->empty()) {
    const auto choice = choices_.find(shown_adapter_);
    return choice != choices_.end() && choice->second.conditions.erase(filter_id) > 0;
  }
  auto [it, inserted] = choices_[shown_adapter_].conditions.try_emplace(filter_id, *condition);
  if (!inserted) {
    if (it->second == *condition) {
      return false;
    }
    it->second = *condition;
  }
  return true;
}

std::vector<std::pair<std::string, std::string>> DebugBreakpointsModel::EnabledFilterOptions(
    std::string_view adapter) const {
  const ExceptionFilterChoice& choice = ChoiceOf(adapter);
  std::vector<std::pair<std::string, std::string>> options;
  options.reserve(choice.enabled.size());
  for (const std::string& filter_id : choice.enabled) {
    const auto condition = choice.conditions.find(filter_id);
    options.emplace_back(filter_id, condition != choice.conditions.end() ? condition->second : std::string{});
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
    const ExceptionFilterChoice& choice = ChoiceOf(shown_adapter_);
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
      row.enabled = Contains(choice.enabled, filter.filter);
      if (const auto it = choice.conditions.find(filter.filter);
          it != choice.conditions.end() && !it->second.empty()) {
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
