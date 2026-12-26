#include "workspace/persistence/SessionTextBudget.h"

#include <algorithm>

#include "persistence/PersistedRecord.h"
#include "workspace/persistence/WorkspacePersistenceFormat.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::workspace {
namespace {

constexpr SessionTextBudget::Limits kLimits{
    .buffer_bytes = kMaxSessionBufferBytes,
    .total_bytes = static_cast<std::size_t>(persistence::kMaxPersistedFileBytes / 4 * 3),
};

SessionTextBudget::Limits& ActiveLimits() {
  static SessionTextBudget::Limits limits = kLimits;
  return limits;
}

struct UnsavedText {
  const editor::TextViewport* view = nullptr;
  const TabEntry* tab = nullptr;
  std::optional<std::size_t> cost;
};

std::optional<std::size_t> StoredBytes(const editor::TextViewport& view, std::size_t buffer_bytes) {
  const editor::LineSpan lines = view.lines();
  if (lines.size() > kMaxSessionBufferLines) {
    return std::nullopt;
  }
  std::size_t text_bytes = 0;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    text_bytes += lines[i].size() + 1;
    if (text_bytes > buffer_bytes) {
      return std::nullopt;
    }
  }
  return text_bytes + lines.size() * kSessionBufferLineRecordBytes;
}

void AddUnsavedText(const editor::TextViewport* view, const TabEntry& tab, std::size_t buffer_bytes,
                    std::vector<UnsavedText>& texts) {
  if (view == nullptr || !view->dirty() ||
      std::ranges::any_of(texts, [view](const UnsavedText& text) { return text.view->SharesDocumentWith(*view); })) {
    return;
  }
  texts.push_back(UnsavedText{.view = view, .tab = &tab, .cost = StoredBytes(*view, buffer_bytes)});
}

}

void SessionTextBudget::SetLimitsForTesting(std::optional<Limits> limits) { ActiveLimits() = limits.value_or(kLimits); }

SessionTextBudget::SessionTextBudget(const ProjectWorkspaceState& state) {
  const Limits limits = ActiveLimits();
  std::vector<UnsavedText> texts;
  for (const EditorGroup& group : state.editor_groups) {
    for (const TabEntry& tab : group.open_tabs) {
      AddUnsavedText(SavedViewOf(tab), tab, limits.buffer_bytes, texts);
      AddUnsavedText(UnsavedCompareSide(tab), tab, limits.buffer_bytes, texts);
    }
  }
  std::ranges::stable_sort(texts, [](const UnsavedText& left, const UnsavedText& right) {
    return left.cost.has_value() && (!right.cost.has_value() || *left.cost < *right.cost);
  });
  std::size_t kept_bytes = 0;
  for (const UnsavedText& text : texts) {
    if (text.cost.has_value() && *text.cost <= limits.total_bytes - kept_bytes) {
      kept_bytes += *text.cost;
    } else {
      left_out_.push_back(LeftOut{.view = text.view, .title = text.tab->title});
    }
  }
}

bool SessionTextBudget::Keeps(const editor::TextViewport& view) const {
  return std::ranges::none_of(left_out_,
                              [&view](const LeftOut& text) { return text.view->SharesDocumentWith(view); });
}

std::string SessionTextBudget::LeftOutNotice() const {
  constexpr std::size_t kNamed = 3;
  if (left_out_.empty()) {
    return {};
  }
  std::string notice = "Unsaved text too large to protect against a crash: ";
  for (std::size_t i = 0; i < std::min(left_out_.size(), kNamed); ++i) {
    notice += (i == 0 ? "" : ", ") + left_out_[i].title;
  }
  if (left_out_.size() > kNamed) {
    notice += " and " + std::to_string(left_out_.size() - kNamed) + " more";
  }
  return notice + ". Save to keep it.";
}

}
