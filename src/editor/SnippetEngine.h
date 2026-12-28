#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "editor/TextViewport.h"

namespace microide::editor {

enum class InsertedIndentation { UnderTheLine, AsWritten };

std::string IndentInsertedText(const TextViewport& viewport, TextPosition at, std::string_view text,
                               InsertedIndentation indentation);

struct SnippetNestedLink {
  int tab = 0;
  std::size_t index = 0;
  int parent_tab = 0;
  std::size_t parent_index = 0;
};

struct SnippetStopRange {
  TextPosition start;
  TextPosition end;
  std::size_t body_order = 0;

  SelectionRange Range() const { return SelectionRange{start, end}; }
};

struct SnippetSessionState {
  bool active = false;
  std::unordered_map<int, std::vector<SnippetStopRange>> ranges_by_tab;
  std::vector<int> navigate_order;
  std::size_t navigate_index = 0;
  std::unordered_map<int, std::vector<std::string>> choices_by_tab;
  std::unordered_map<int, std::size_t> choice_index_by_tab;
  std::vector<TextPosition> saved_secondary_carets;
  std::vector<SnippetNestedLink> nested_links;
  std::uint64_t tracked_content_revision = 0;

  void Reset(TextViewport* viewport_restore_secondary_to);
};

struct SnippetParseResult {
  static constexpr std::size_t kNoParent = static_cast<std::size_t>(-1);
  std::string expanded;
  struct Occurrence {
    int tab_stop = 0;
    std::size_t start_off = 0;
    std::size_t end_off = 0;
    std::vector<std::string> choices;
    std::size_t parent = kNoParent;
  };
  std::vector<Occurrence> occurrences;
  bool rejected = false;
};

using SnippetVariableResolver =
    std::function<std::optional<std::string>(std::string_view name)>;

SnippetParseResult ParseSnippetBody(std::string_view body,
                                    const SnippetVariableResolver& resolve_variable = {});

struct SnippetSurroundings {
  std::filesystem::path project_root;
  std::string selected_text;
  std::function<std::optional<std::string>()> read_clipboard;
};

std::optional<std::string> ResolveEditorSnippetVariable(const TextViewport& viewport,
                                                        const SelectionRange& trigger,
                                                        std::string_view name,
                                                        const SnippetSurroundings& surroundings = {});

TextPosition PositionAfterOffsetInExpanded(TextPosition trigger_start,
                                           std::string_view expanded_flat,
                                           std::size_t offset);

bool ExpandSnippetAtSelection(TextViewport& viewport,
                              SnippetSessionState& session,
                              const SelectionRange& trigger_range,
                              std::string_view snippet_body,
                              InsertedIndentation indentation = InsertedIndentation::UnderTheLine,
                              const SnippetSurroundings& surroundings = {});

void CommitSnippetSession(TextViewport& viewport, SnippetSessionState& session);

bool SnippetNavigateTab(TextViewport& viewport, SnippetSessionState& session, bool backward);
bool SnippetHandleEscape(TextViewport& viewport, SnippetSessionState& session);
void SnippetOnCaretMoved(TextViewport& viewport, SnippetSessionState& session);
void SnippetOnBufferChanged(TextViewport& viewport, SnippetSessionState& session);

bool SnippetTryInsertText(TextViewport& viewport, SnippetSessionState& session, std::string_view text);
bool SnippetTryBackspace(TextViewport& viewport, SnippetSessionState& session);
bool SnippetTryDeleteForward(TextViewport& viewport, SnippetSessionState& session);

}
