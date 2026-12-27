#include "workspace/render/SingleLineViewMetrics.h"

#include <algorithm>
#include <vector>

#include "editor/SingleLineEditor.h"
#include "render/TextRenderer.h"
#include "util/StringUtil.h"

namespace microide::workspace {

namespace {

class PrefixedText {
 public:
  PrefixedText(std::string_view prefix, std::string_view body) : prefix_(prefix), body_(body) {}

  std::size_t size() const { return prefix_.size() + body_.size(); }

  std::size_t Next(std::size_t pos) const {
    return pos < prefix_.size() ? util::NextUtf8Boundary(prefix_, pos)
                                : prefix_.size() + util::NextUtf8Boundary(body_, pos - prefix_.size());
  }

  std::string_view Segment(std::size_t start, std::size_t end) const {
    return end <= prefix_.size() ? prefix_.substr(start, end - start)
                                 : body_.substr(start - prefix_.size(), end - start);
  }

 private:
  std::string_view prefix_;
  std::string_view body_;
};

struct CaretWindow {
  std::size_t start = 0;
  float caret_x = 0.0f;
};

CaretWindow WindowEndingAtCaret(const render::TextRenderer& text_renderer, const PrefixedText& text,
                                std::size_t caret_byte, float available_width) {
  struct CharEntry {
    std::size_t start;
    float width;
  };
  thread_local std::vector<CharEntry> before_caret;
  before_caret.clear();
  for (std::size_t pos = 0; pos < caret_byte;) {
    const std::size_t next = text.Next(pos);
    before_caret.push_back({pos, text_renderer.MeasureWidth(text.Segment(pos, next))});
    pos = next;
  }
  CaretWindow window{.start = caret_byte};
  for (auto entry = before_caret.rbegin(); entry != before_caret.rend(); ++entry) {
    if (window.caret_x + entry->width > available_width) {
      break;
    }
    window.caret_x += entry->width;
    if (entry->width > 0.0f || entry->start == 0) {
      window.start = entry->start;
    }
  }
  return window;
}

}

SingleLineViewMetrics ComputeSingleLineViewMetrics(const render::TextRenderer& text_renderer,
                                                   const editor::SingleLineEditor& state,
                                                   std::string_view prefix,
                                                   float available_width) {
  const std::string_view body = state.text();
  const PrefixedText text(prefix, body);
  const std::size_t prefix_len = prefix.size();
  const std::size_t total_len = text.size();
  const std::size_t cursor_byte = std::min(prefix_len + state.caret(), total_len);
  const auto [view_start, cursor_x] = WindowEndingAtCaret(text_renderer, text, cursor_byte, available_width);

  float right_accum = cursor_x;
  std::size_t view_end = cursor_byte;
  while (view_end < total_len) {
    const std::size_t next = text.Next(view_end);
    const float char_w = text_renderer.MeasureWidth(text.Segment(view_end, next));
    if (right_accum + char_w > available_width) {
      break;
    }
    right_accum += char_w;
    view_end = next;
  }

  std::optional<std::pair<std::size_t, std::size_t>> selection_bytes;
  if (const auto sel = state.Selection(); sel.has_value()) {
    const std::size_t sel_start_full = prefix.size() + sel->start;
    const std::size_t sel_end_full = prefix.size() + sel->end;
    if (sel_start_full < view_end && sel_end_full > view_start) {
      const std::size_t clamped_start = std::max(sel_start_full, view_start) - view_start;
      const std::size_t clamped_end = std::min(sel_end_full, view_end) - view_start;
      if (clamped_start < clamped_end) {
        selection_bytes = {clamped_start, clamped_end};
      }
    }
  }

  std::string displayed_text;
  if (view_end > view_start) {
    if (view_end <= prefix_len || view_start >= prefix_len) {
      displayed_text.assign(text.Segment(view_start, view_end));
    } else {
      displayed_text.reserve(view_end - view_start);
      displayed_text.append(prefix.substr(view_start));
      displayed_text.append(body.substr(0, view_end - prefix_len));
    }
  }

  return SingleLineViewMetrics{
      .displayed_text = std::move(displayed_text),
      .cursor_x = cursor_x,
      .selection_bytes = selection_bytes,
  };
}

std::size_t SingleLineByteOffsetAt(const render::TextRenderer& text_renderer,
                                   const editor::SingleLineEditor& state,
                                   std::string_view prefix,
                                   float available_width,
                                   float relative_x) {
  const PrefixedText text(prefix, state.text());
  const std::size_t caret_byte = std::min(prefix.size() + state.caret(), text.size());
  const std::size_t view_start = WindowEndingAtCaret(text_renderer, text, caret_byte, available_width).start;
  std::size_t boundary = view_start;
  float x = 0.0f;
  while (relative_x > x && x <= available_width && boundary < text.size()) {
    const std::size_t next = text.Next(boundary);
    const float width = text_renderer.MeasureWidth(text.Segment(boundary, next));
    if (relative_x <= x + width * 0.5f) {
      break;
    }
    x += width;
    boundary = next;
  }
  return boundary > prefix.size() ? boundary - prefix.size() : 0;
}

std::size_t FittingTailStart(std::string_view text, float available_width,
                             const std::function<float(std::string_view)>& measure) {
  if (measure(text) <= available_width) {
    return 0;
  }
  std::size_t start = text.size();
  while (start > 0) {
    const std::size_t previous = util::PreviousUtf8Boundary(text, start);
    if (measure(text.substr(previous)) > available_width) {
      break;
    }
    start = previous;
  }
  return util::Utf8PastMarks(text, start);
}

}
