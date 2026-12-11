#include "workspace/lsp/HoverPresentation.h"

#include <algorithm>
#include <optional>

#include "workspace/WorkspaceUiText.h"

namespace microide::workspace {

namespace {

constexpr std::string_view kProvidedBy = "provided by ";

std::optional<std::string> ProvidedBySource(const MarkdownText& markdown, const MarkdownLine& line) {
  if (line.kind != MarkdownLineKind::Prose) {
    return std::nullopt;
  }
  const std::string text = markdown.LineText(line);
  if (!text.starts_with(kProvidedBy)) {
    return std::nullopt;
  }
  std::string_view name = std::string_view(text).substr(kProvidedBy.size());
  while (!name.empty() && (name.front() == '"' || name.front() == '<' || name.front() == ' ')) {
    name.remove_prefix(1);
  }
  while (!name.empty() && (name.back() == '"' || name.back() == '>' || name.back() == ' ')) {
    name.remove_suffix(1);
  }
  return std::string(name);
}

std::optional<std::uint32_t> FirstLineOf(const MarkdownText& markdown, MarkdownLineKind kind) {
  const auto it = std::find_if(markdown.lines.begin(), markdown.lines.end(),
                               [kind](const MarkdownLine& line) { return line.kind == kind; });
  if (it == markdown.lines.end()) {
    return std::nullopt;
  }
  return static_cast<std::uint32_t>(it - markdown.lines.begin());
}

}

std::string HoverPresentation::PlainText() const {
  std::string text;
  const auto append = [&](std::uint32_t index) {
    if (!text.empty()) {
      text.push_back('\n');
    }
    text += markdown.LineText(markdown.lines[index]);
  };
  for (const std::uint32_t index : header_lines) {
    append(index);
  }
  for (const std::uint32_t index : body_lines) {
    append(index);
  }
  return text;
}

void PresentHover(MarkdownRenderer& renderer, std::string_view markdown, std::string_view definition_chord,
                  HoverPresentation& out) {
  out.header_lines.clear();
  out.body_lines.clear();
  out.source.clear();
  renderer.Render(markdown, out.markdown);
  const std::vector<MarkdownLine>& lines = out.markdown.lines;
  const std::uint32_t count = static_cast<std::uint32_t>(lines.size());
  if (const std::optional<std::uint32_t> code = FirstLineOf(out.markdown, MarkdownLineKind::Code)) {
    for (std::uint32_t i = *code; i < count && lines[i].kind == MarkdownLineKind::Code; ++i) {
      out.header_lines.push_back(i);
    }
  } else if (const std::optional<std::uint32_t> heading = FirstLineOf(out.markdown, MarkdownLineKind::Heading)) {
    out.header_lines.push_back(*heading);
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    if (std::find(out.header_lines.begin(), out.header_lines.end(), i) != out.header_lines.end() ||
        lines[i].kind == MarkdownLineKind::Heading) {
      continue;
    }
    if (std::optional<std::string> source = ProvidedBySource(out.markdown, lines[i])) {
      out.source = std::move(*source);
      continue;
    }
    const bool is_break = lines[i].kind == MarkdownLineKind::Break;
    const bool after_break = out.body_lines.empty() || lines[out.body_lines.back()].kind == MarkdownLineKind::Break;
    if (is_break && after_break) {
      continue;
    }
    out.body_lines.push_back(i);
  }
  while (!out.body_lines.empty() && lines[out.body_lines.back()].kind == MarkdownLineKind::Break) {
    out.body_lines.pop_back();
  }
  const std::string definition =
      definition_chord.empty() ? std::string{} : std::string(definition_chord) + " definition";
  out.footer = out.empty() ? std::string{} : JoinHintSegments({out.source, definition});
}

}
