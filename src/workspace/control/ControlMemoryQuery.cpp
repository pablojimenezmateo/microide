#include "workspace/control/ControlMemoryQuery.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "editor/TextViewport.h"
#include "workspace/WorkspaceContext.h"
#include "workspace/state/WorkspaceTabState.h"

namespace microide::workspace {
namespace {

util::JsonValue Bytes(std::size_t bytes) { return util::JsonValue(static_cast<std::int64_t>(bytes)); }

struct ViewOfTab {
  const editor::TextViewport* viewport = nullptr;
  const char* kind = "editor";
};

std::size_t TextBytes(const compare::CompareTextBuffer& text) { return text != nullptr ? text->capacity() : 0; }

std::size_t DiffBytes(const CompareTabState& compare) {
  std::size_t bytes = TextBytes(compare.left_content);
  if (compare.model.left_source != compare.left_content) {
    bytes += TextBytes(compare.model.left_source);
  }
  if (compare.model.right_source != compare.left_content && compare.model.right_source != compare.model.left_source) {
    bytes += TextBytes(compare.model.right_source);
  }
  bytes += compare.model.rows.capacity() * sizeof(compare::CompareRow);
  bytes += compare.model.hunks.capacity() * sizeof(compare::CompareHunk);
  bytes += compare.presentation.rows.capacity() * sizeof(compare::ComparePresentationRow);
  bytes += compare.wrap_layout.ApproximateResidentBytes();
  bytes += (compare.left_line_rows.capacity() + compare.right_line_rows.capacity()) * sizeof(std::uint32_t);
  return bytes;
}

ViewOfTab LoadedViewOf(const TabEntry& tab) {
  if (tab.kind == TabEntry::Kind::Compare && tab.compare.has_value()) {
    return {&tab.compare->right_viewport, "compare-right"};
  }
  if (tab.kind == TabEntry::Kind::Merge && tab.merge.has_value()) {
    return {&tab.merge->result_viewport, "merge-result"};
  }
  return {LoadedBufferViewOf(tab), "editor"};
}

}

util::JsonValue BuildControlMemoryJson(const WorkspaceContext& context) {
  std::vector<const ProjectWorkspaceState*> projects{&context.current_project_state};
  const ProjectCatalogState& catalog = context.project_catalog;
  for (std::size_t i = 0; i < catalog.entries.size(); ++i) {
    if (i != catalog.active_index && catalog.entries[i] != nullptr) {
      projects.push_back(catalog.entries[i].get());
    }
  }
  std::vector<const void*> documents;
  editor::TextViewportDerivedCacheBytes caches;
  std::size_t text_bytes = 0;
  std::size_t diff_bytes = 0;
  util::JsonArray views;
  for (const ProjectWorkspaceState* project : projects) {
    for (const EditorGroup& group : project->editor_groups) {
      for (const TabEntry& tab : group.open_tabs) {
        const ViewOfTab view = LoadedViewOf(tab);
        if (view.viewport == nullptr) {
          continue;
        }
        const auto known = std::find(documents.begin(), documents.end(), view.viewport->document_identity());
        const bool first_view = known == documents.end();
        const std::size_t document = static_cast<std::size_t>(known - documents.begin());
        if (first_view) {
          documents.push_back(view.viewport->document_identity());
        }
        const editor::TextViewportDerivedCacheBytes bytes = view.viewport->DerivedCacheBytes();
        util::JsonObject row;
        row["project"] = util::JsonValue(project->root.generic_string());
        row["group"] = Bytes(static_cast<std::size_t>(&group - project->editor_groups.data()));
        row["tab"] = Bytes(static_cast<std::size_t>(&tab - group.open_tabs.data()));
        row["kind"] = util::JsonValue(std::string(view.kind));
        row["path"] = util::JsonValue(view.viewport->path().generic_string());
        row["document"] = Bytes(document);
        row["lines"] = Bytes(view.viewport->line_count());
        row["textBytes"] = Bytes(first_view ? view.viewport->content_bytes() : 0);
        row["undoHistory"] = Bytes(first_view ? bytes.undo_history : 0);
        row["layoutCache"] = Bytes(bytes.layout_cache);
        row["highlightTokens"] = Bytes(bytes.highlight_tokens);
        row["highlightStates"] = Bytes(bytes.highlight_states);
        row["caretCaches"] = Bytes(bytes.caret_caches);
        const std::size_t diff =
            tab.kind == TabEntry::Kind::Compare && tab.compare.has_value() ? DiffBytes(*tab.compare) : 0;
        row["diff"] = Bytes(diff);
        diff_bytes += diff;
        views.push_back(util::JsonValue(std::move(row)));
        caches.layout_cache += bytes.layout_cache;
        caches.highlight_tokens += bytes.highlight_tokens;
        caches.highlight_states += bytes.highlight_states;
        caches.caret_caches += bytes.caret_caches;
        if (first_view) {
          caches.undo_history += bytes.undo_history;
          text_bytes += view.viewport->content_bytes();
        }
      }
    }
  }
  util::JsonObject totals;
  totals["documents"] = Bytes(documents.size());
  totals["textBytes"] = Bytes(text_bytes);
  totals["undoHistory"] = Bytes(caches.undo_history);
  totals["layoutCache"] = Bytes(caches.layout_cache);
  totals["highlightTokens"] = Bytes(caches.highlight_tokens);
  totals["highlightStates"] = Bytes(caches.highlight_states);
  totals["caretCaches"] = Bytes(caches.caret_caches);
  totals["diff"] = Bytes(diff_bytes);
  util::JsonObject memory;
  memory["views"] = util::JsonValue(std::move(views));
  memory["totals"] = util::JsonValue(std::move(totals));
  return util::JsonValue(std::move(memory));
}

}
