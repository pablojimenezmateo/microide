#include "mobile/NoteView.h"

#include <algorithm>
#include <cstddef>
#include <utility>

#include "mobile/ShownText.h"
#include "workspace/markdown/MarkdownBlocks.h"
#include "workspace/markdown/MarkdownScope.h"

namespace microide::mobile {

namespace {

using util::JsonArray;
using util::JsonObject;
using workspace::MarkdownAlign;
using workspace::MarkdownBlock;
using workspace::MarkdownBlockKind;
using workspace::MarkdownDocument;
using workspace::MarkdownListMarker;
using workspace::MarkdownRun;
using workspace::MarkdownStyle;

std::string_view KindName(MarkdownBlockKind kind) {
  switch (kind) {
    case MarkdownBlockKind::Paragraph:
      return "paragraph";
    case MarkdownBlockKind::Heading:
      return "heading";
    case MarkdownBlockKind::Code:
      return "code";
    case MarkdownBlockKind::FrontMatter:
      return "front_matter";
    case MarkdownBlockKind::Rule:
      return "rule";
    case MarkdownBlockKind::Table:
      return "table";
    case MarkdownBlockKind::Image:
      return "image";
  }
  return "paragraph";
}

std::string_view MarkerName(MarkdownListMarker marker) {
  switch (marker) {
    case MarkdownListMarker::None:
      return "none";
    case MarkdownListMarker::Bullet:
      return "bullet";
    case MarkdownListMarker::Ordered:
      return "ordered";
    case MarkdownListMarker::TaskOpen:
      return "task_open";
    case MarkdownListMarker::TaskDone:
      return "task_done";
  }
  return "none";
}

std::string_view AlignName(MarkdownAlign align) {
  switch (align) {
    case MarkdownAlign::Center:
      return "center";
    case MarkdownAlign::Right:
      return "right";
    case MarkdownAlign::None:
    case MarkdownAlign::Left:
      break;
  }
  return "left";
}

bool IsTask(MarkdownListMarker marker) {
  return marker == MarkdownListMarker::TaskOpen || marker == MarkdownListMarker::TaskDone;
}

struct SourceLine {
  std::size_t begin = 0;
  std::string_view text;
};

std::optional<SourceLine> LineAt(std::string_view source, std::uint32_t line) {
  std::size_t begin = 0;
  for (; line > 0; --line) {
    const std::size_t end = source.find('\n', begin);
    if (end == std::string_view::npos) {
      return std::nullopt;
    }
    begin = end + 1;
  }
  std::string_view text = source.substr(begin, source.find('\n', begin) - begin);
  if (text.ends_with('\r')) {
    text.remove_suffix(1);
  }
  return SourceLine{.begin = begin, .text = text};
}

JsonObject RunJson(const MarkdownDocument& doc, const MarkdownRun& run) {
  const bool strong = run.style == MarkdownStyle::Strong || run.style == MarkdownStyle::StrongEmphasis;
  const bool emphasis = run.style == MarkdownStyle::Emphasis || run.style == MarkdownStyle::StrongEmphasis;
  return JsonObject{{"text", std::string(doc.text.RunText(run))},
                    {"strong", strong},
                    {"emphasis", emphasis},
                    {"code", run.style == MarkdownStyle::Code},
                    {"strike", run.strike},
                    {"link", run.link == 0 ? std::string() : std::string(doc.text.Destination(run.link))}};
}

JsonArray LinesJson(const MarkdownDocument& doc, const MarkdownBlock& block) {
  JsonArray lines;
  for (std::uint32_t at = 0; at < block.line_count; ++at) {
    const workspace::MarkdownLine& line = doc.text.lines[block.first_line + at];
    JsonArray runs;
    for (std::uint32_t run = 0; run < line.run_count; ++run) {
      runs.push_back(RunJson(doc, doc.text.runs[line.first_run + run]));
    }
    lines.push_back(std::move(runs));
  }
  return lines;
}

std::string ImageFile(std::string_view destination, const std::filesystem::path& note,
                      const std::filesystem::path& root) {
  const std::optional<std::filesystem::path> path =
      workspace::ResolveMarkdownImagePath(destination, note, root);
  return path.has_value() && workspace::StaysInTreeOnDisk(*path, root) ? path->string() : std::string();
}

}

JsonArray RenderNote(std::string_view source, const std::filesystem::path& note, const std::filesystem::path& root) {
  MarkdownDocument doc;
  workspace::MarkdownBlockParser().Parse(source, doc);
  JsonArray blocks;
  for (const MarkdownBlock& block : doc.blocks) {
    JsonArray aligns;
    for (std::uint32_t column = 0; column < block.columns; ++column) {
      aligns.push_back(std::string(AlignName(doc.alignments[block.first_align + column])));
    }
    const std::optional<SourceLine> task = IsTask(block.marker) ? LineAt(source, block.source_first) : std::nullopt;
    blocks.push_back(JsonObject{
        {"kind", std::string(KindName(block.kind))},
        {"level", static_cast<std::int64_t>(block.heading_level)},
        {"quote", static_cast<std::int64_t>(block.quote_depth)},
        {"indent", static_cast<std::int64_t>(block.list_depth)},
        {"marker", std::string(MarkerName(block.marker))},
        {"ordinal", static_cast<std::int64_t>(block.ordinal)},
        {"lines", LinesJson(doc, block)},
        {"aligns", std::move(aligns)},
        {"image", block.kind == MarkdownBlockKind::Image ? ImageFile(doc.text.Destination(block.image), note, root)
                                                         : std::string()},
        {"source_line", static_cast<std::int64_t>(block.source_first)},
        {"source_text", task.has_value() ? std::string(task->text) : std::string()}});
  }
  return blocks;
}

std::optional<std::string> WithTaskToggled(std::string_view source, std::uint32_t line, std::string_view shown) {
  const std::optional<SourceLine> at = LineAt(source, line);
  if (!at.has_value() || ShownText(at->text) != shown) {
    return std::nullopt;
  }
  MarkdownDocument doc;
  workspace::MarkdownBlockParser().Parse(source, doc);
  const bool is_task = std::ranges::any_of(doc.blocks, [line](const MarkdownBlock& block) {
    return block.source_first == line && IsTask(block.marker);
  });
  const std::size_t box = at->text.find('[');
  if (!is_task || box == std::string_view::npos || box + 2 >= at->text.size() || at->text[box + 2] != ']') {
    return std::nullopt;
  }
  std::string toggled(source);
  char& mark = toggled[at->begin + box + 1];
  mark = mark == ' ' ? 'x' : ' ';
  return toggled;
}

}
