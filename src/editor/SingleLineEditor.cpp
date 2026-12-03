#include "editor/SingleLineEditor.h"

#include <algorithm>
#include <cctype>

#include "editor/EditTypes.h"
#include "editor/WordBoundary.h"
#include "util/StringUtil.h"

namespace microide::editor {

namespace {

std::string CollapseLineBreaksToSpaces(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  bool pending_break = false;
  bool wrote_any = false;
  for (const char ch : input) {
    if (ch == '\r' || ch == '\n') {
      pending_break = true;
      continue;
    }
    if (pending_break && wrote_any) {
      out.push_back(' ');
    }
    pending_break = false;
    out.push_back(ch);
    wrote_any = true;
  }
  return out;
}

std::size_t ClampCaret(std::string_view text, std::size_t offset) {
  offset = std::min(offset, text.size());
  while (offset > 0 && offset < text.size() &&
         (static_cast<unsigned char>(text[offset]) & 0xC0) == 0x80) {
    --offset;
  }
  return offset;
}

}

SingleLineEditor::SingleLineEditor(std::string text) {
  SetText(std::move(text));
}

SingleLineSnapshot SingleLineEditor::Snapshot() const {
  return SingleLineSnapshot{
      .text = text_,
      .caret = caret_,
      .selection_anchor = selection_anchor_,
  };
}

void SingleLineEditor::SetText(std::string text) {
  (void)util::TruncateUtf8ToByteBudget(text, kMaxBytes);
  if (text.find_first_of("\r\n") != std::string::npos) {
    text = CollapseLineBreaksToSpaces(text);
  }
  text_ = std::move(text);
  caret_ = text_.size();
  selection_anchor_.reset();
}

void SingleLineEditor::Append(std::string text) {
  (void)util::TruncateUtf8ToByteBudget(text, kMaxBytes - std::min(kMaxBytes, text_.size()));
  if (text.empty()) {
    return;
  }
  if (text.find_first_of("\r\n") != std::string::npos) {
    text = CollapseLineBreaksToSpaces(text);
    if (text.empty()) {
      return;
    }
  }
  Normalize();
  text_.append(text);
  caret_ = text_.size();
  selection_anchor_.reset();
}

void SingleLineEditor::SetCaret(std::size_t caret) {
  caret_ = caret;
  Normalize();
}

void SingleLineEditor::SetSelectionAnchor(std::optional<std::size_t> selection_anchor) {
  selection_anchor_ = selection_anchor;
  Normalize();
}

void SingleLineEditor::ExtendSelectionTo(std::size_t caret) {
  if (!selection_anchor_.has_value()) {
    selection_anchor_ = caret_;
  }
  caret_ = caret;
  Normalize();
}

std::optional<SingleLineSelection> SingleLineEditor::Selection() const {
  if (!selection_anchor_.has_value() || *selection_anchor_ == caret_) {
    return std::nullopt;
  }
  return SingleLineSelection{
      .start = std::min(*selection_anchor_, caret_),
      .end = std::max(*selection_anchor_, caret_),
  };
}

bool SingleLineEditor::HasSelection() const {
  return Selection().has_value();
}

std::string SingleLineEditor::SelectedText() const {
  const auto selection = Selection();
  if (!selection.has_value()) {
    return {};
  }
  return text_.substr(selection->start, selection->end - selection->start);
}

bool SingleLineEditor::Insert(std::string_view input) {
  Normalize();
  const auto selection = Selection();
  const std::size_t kept = text_.size() - (selection.has_value() ? selection->end - selection->start : 0);
  input = input.substr(0, util::Utf8ByteBudgetPrefixLength(input, kMaxBytes - std::min(kMaxBytes, kept)));
  if (input.empty()) {
    return false;
  }
  if (input.find_first_of("\r\n") != std::string_view::npos) {
    const std::string sanitized = CollapseLineBreaksToSpaces(input);
    if (sanitized.empty()) {
      return false;
    }
    return Insert(sanitized);
  }
  Normalize();
  (void)DeleteSelection();
  text_.insert(caret_, input);
  caret_ += input.size();
  selection_anchor_.reset();
  return true;
}

bool SingleLineEditor::Backspace() {
  Normalize();
  if (DeleteSelection()) {
    return true;
  }
  if (caret_ == 0) {
    return false;
  }
  const std::size_t previous = util::PreviousUtf8Boundary(text_, caret_);
  text_.erase(previous, caret_ - previous);
  caret_ = previous;
  return true;
}

bool SingleLineEditor::DeleteForward() {
  Normalize();
  if (DeleteSelection()) {
    return true;
  }
  if (caret_ >= text_.size()) {
    return false;
  }
  const std::size_t next = util::NextUtf8Boundary(text_, caret_);
  text_.erase(caret_, next - caret_);
  return true;
}

bool SingleLineEditor::MoveLeft(bool extend_selection) {
  Normalize();
  if (!extend_selection && HasSelection()) {
    caret_ = Selection()->start;
    selection_anchor_.reset();
    return true;
  }
  if (caret_ == 0) {
    return false;
  }
  BeginSelectionIfNeeded(extend_selection);
  caret_ = util::PreviousUtf8Boundary(text_, caret_);
  Normalize();
  return true;
}

bool SingleLineEditor::MoveRight(bool extend_selection) {
  Normalize();
  if (!extend_selection && HasSelection()) {
    caret_ = Selection()->end;
    selection_anchor_.reset();
    return true;
  }
  if (caret_ >= text_.size()) {
    return false;
  }
  BeginSelectionIfNeeded(extend_selection);
  caret_ = util::NextUtf8Boundary(text_, caret_);
  Normalize();
  return true;
}

bool SingleLineEditor::MoveWordLeft(bool extend_selection) {
  Normalize();
  if (caret_ == 0) {
    if (!extend_selection && HasSelection()) {
      selection_anchor_.reset();
      return true;
    }
    return false;
  }
  BeginSelectionIfNeeded(extend_selection);
  caret_ = WordBoundaryLeft(text_, caret_);
  Normalize();
  return true;
}

bool SingleLineEditor::MoveWordRight(bool extend_selection) {
  Normalize();
  if (caret_ >= text_.size()) {
    if (!extend_selection && HasSelection()) {
      selection_anchor_.reset();
      return true;
    }
    return false;
  }
  BeginSelectionIfNeeded(extend_selection);
  caret_ = WordBoundaryRight(text_, caret_);
  Normalize();
  return true;
}

bool SingleLineEditor::DeleteWordLeft() {
  Normalize();
  if (DeleteSelection()) {
    return true;
  }
  if (caret_ == 0) {
    return false;
  }
  const std::size_t target = DeleteWordBoundaryLeft(text_, caret_);
  text_.erase(target, caret_ - target);
  caret_ = target;
  return true;
}

bool SingleLineEditor::DeleteWordRight() {
  Normalize();
  if (DeleteSelection()) {
    return true;
  }
  if (caret_ >= text_.size()) {
    return false;
  }
  const std::size_t target = DeleteWordBoundaryRight(text_, caret_);
  text_.erase(caret_, target - caret_);
  return true;
}

bool SingleLineEditor::MoveHome(bool extend_selection) {
  Normalize();
  if (caret_ == 0 && (!extend_selection || !HasSelection())) {
    return false;
  }
  BeginSelectionIfNeeded(extend_selection);
  caret_ = 0;
  Normalize();
  return true;
}

bool SingleLineEditor::MoveEnd(bool extend_selection) {
  Normalize();
  if (caret_ == text_.size() && (!extend_selection || !HasSelection())) {
    return false;
  }
  BeginSelectionIfNeeded(extend_selection);
  caret_ = text_.size();
  Normalize();
  return true;
}

bool SingleLineEditor::SelectWordAt(std::size_t byte_offset) {
  Normalize();
  const WordSpan span = WordSelectionRunAt(text_, std::min(byte_offset, text_.size()));
  if (span.empty()) {
    return false;
  }
  selection_anchor_ = span.start;
  caret_ = span.end;
  return true;
}

bool SingleLineEditor::SelectAll() {
  Normalize();
  if (text_.empty()) {
    caret_ = 0;
    selection_anchor_.reset();
    return false;
  }
  selection_anchor_ = 0;
  caret_ = text_.size();
  return true;
}

bool SingleLineEditor::DeleteSelection() {
  Normalize();
  const auto selection = Selection();
  if (!selection.has_value()) {
    return false;
  }
  text_.erase(selection->start, selection->end - selection->start);
  caret_ = selection->start;
  selection_anchor_.reset();
  return true;
}

std::string SingleLineEditor::CopySelection() const {
  return SelectedText();
}

std::optional<std::string> SingleLineEditor::CutSelection() {
  std::string selection = SelectedText();
  if (selection.empty() || !DeleteSelection()) {
    return std::nullopt;
  }
  return selection;
}

bool SingleLineEditor::Paste(std::string_view text) {
  return Insert(text);
}

void SingleLineEditor::Normalize() {
  caret_ = ClampCaret(text_, caret_);
  if (selection_anchor_.has_value()) {
    *selection_anchor_ = ClampCaret(text_, *selection_anchor_);
    if (*selection_anchor_ == caret_) {
      selection_anchor_.reset();
    }
  }
}

void SingleLineEditor::ClearSelection() {
  selection_anchor_.reset();
}

void SingleLineEditor::BeginSelectionIfNeeded(bool extend_selection) {
  if (extend_selection) {
    if (!selection_anchor_.has_value()) {
      selection_anchor_ = caret_;
    }
    return;
  }
  ClearSelection();
}

}
