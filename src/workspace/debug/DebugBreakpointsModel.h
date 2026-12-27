#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "editor/BreakpointStore.h"
#include "editor/FunctionBreakpointStore.h"
#include "workspace/debug/DapProtocol.h"

namespace microide::workspace {

struct DebugBreakpointRowView {
  enum class Kind { Header, ExceptionFilter, Breakpoint, FunctionBreakpoint };
  Kind kind = Kind::Breakpoint;
  std::string display;
  std::string secondary;
  std::string filter_id;
  bool supports_condition = false;
  bool enabled = false;
  std::filesystem::path path;
  std::size_t line = 0;
  std::uint64_t breakpoint_id = 0;
  std::string function_name;
  std::size_t function_index = 0;
  bool failed = false;
};

struct ExceptionFilterChoice {
  std::vector<std::string> enabled;
  std::map<std::string, std::string> conditions;
  bool seeded = false;

  bool IsUnset() const { return enabled.empty() && conditions.empty() && !seeded; }
  bool operator==(const ExceptionFilterChoice&) const = default;
};

class DebugBreakpointsModel {
 public:
  using FilterChoices = std::map<std::string, ExceptionFilterChoice, std::less<>>;
  const FilterChoices& FilterChoicesByAdapter() const { return choices_; }
  void SetFilterChoices(FilterChoices choices) { choices_ = std::move(choices); }
  const ExceptionFilterChoice& ChoiceOf(std::string_view adapter) const;

  bool SetAdvertisedFilters(std::string_view adapter, const std::vector<dap_protocol::DapExceptionFilter>& filters);
  const std::vector<dap_protocol::DapExceptionFilter>& AdvertisedFilters() const {
    return advertised_;
  }
  const std::string& ShownAdapter() const { return shown_adapter_; }

  bool ToggleFilter(const std::string& filter_id);
  bool IsEnabled(const std::string& filter_id) const;

  const std::map<std::string, std::string>& FilterConditions() const { return ChoiceOf(shown_adapter_).conditions; }
  bool SetFilterCondition(const std::string& filter_id, std::optional<std::string> condition);
  std::vector<std::pair<std::string, std::string>> EnabledFilterOptions(std::string_view adapter) const;

  void Rebuild(const editor::BreakpointStore& breakpoints,
               const editor::FunctionBreakpointStore& function_breakpoints);
  int RebuildFollowingRow(int row, const editor::BreakpointStore& breakpoints,
                          const editor::FunctionBreakpointStore& function_breakpoints);

  const std::vector<DebugBreakpointRowView>& Rows() const { return rows_; }
  std::size_t RowCount() const { return rows_.size(); }

 private:
  bool Advertises(const std::string& filter_id) const;

  FilterChoices choices_;
  std::string shown_adapter_;
  std::vector<dap_protocol::DapExceptionFilter> advertised_;
  std::vector<DebugBreakpointRowView> rows_;
  mutable std::vector<editor::BreakpointStore::FileBreakpointsView> file_views_scratch_;
};

}
