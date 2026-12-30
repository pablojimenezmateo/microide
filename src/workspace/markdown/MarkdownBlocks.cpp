#include "workspace/markdown/MarkdownBlocks.h"

#include <algorithm>
#include <optional>

#include "workspace/markdown/MarkdownSyntax.h"

namespace microide::workspace {
namespace {

using namespace markdown_syntax;

constexpr std::size_t kTabStop = 4;
constexpr std::size_t kIndentedCodeColumns = 4;
constexpr std::size_t kMaxNesting = 32;

bool IsBlank(std::string_view text) { return TrimRight(text).empty(); }

bool IsFrontMatterFence(std::string_view line) { return TrimRight(line) == "---"; }

bool ClosesFrontMatter(std::string_view line) {
  const std::string_view body = TrimRight(line);
  return body == "---" || body == "...";
}

std::string_view TrimBoth(std::string_view text) { return TrimRight(TrimLeft(text)); }

void SplitRow(std::string_view row, std::vector<std::string_view>& cells) {
  cells.clear();
  row = TrimBoth(row);
  if (row.starts_with('|')) {
    row.remove_prefix(1);
  }
  if (row.ends_with('|') && !(row.size() >= 2 && row[row.size() - 2] == '\\')) {
    row.remove_suffix(1);
  }
  std::size_t cell_begin = 0;
  for (std::size_t i = 0; i < row.size();) {
    const char c = row[i];
    if (c == '\\' && i + 1 < row.size()) {
      i += 2;
      continue;
    }
    if (c == '`') {
      std::size_t ticks = 0;
      while (i + ticks < row.size() && row[i + ticks] == '`') {
        ++ticks;
      }
      const std::string_view run = row.substr(i, ticks);
      const std::size_t close = row.find(run, i + ticks);
      i = close == std::string_view::npos ? i + ticks : close + ticks;
      continue;
    }
    if (c == '|') {
      cells.push_back(TrimBoth(row.substr(cell_begin, i - cell_begin)));
      cell_begin = i + 1;
    }
    ++i;
  }
  cells.push_back(TrimBoth(row.substr(cell_begin)));
}

std::optional<MarkdownAlign> DelimiterAlign(std::string_view cell) {
  if (cell.empty()) {
    return std::nullopt;
  }
  const bool left = cell.front() == ':';
  const bool right = cell.size() > 1 && cell.back() == ':';
  const std::string_view dashes = cell.substr(left ? 1 : 0, cell.size() - (left ? 1 : 0) - (right ? 1 : 0));
  if (dashes.empty() || dashes.find_first_not_of('-') != std::string_view::npos) {
    return std::nullopt;
  }
  if (left && right) {
    return MarkdownAlign::Center;
  }
  if (right) {
    return MarkdownAlign::Right;
  }
  return left ? MarkdownAlign::Left : MarkdownAlign::None;
}

std::optional<MarkdownListMarker> TaskMarker(std::string_view rest, std::size_t& consumed) {
  if (rest.size() < 3 || rest[0] != '[' || rest[2] != ']' ||
      (rest.size() > 3 && rest[3] != ' ' && rest[3] != '\t')) {
    return std::nullopt;
  }
  if (rest[1] != ' ' && rest[1] != 'x' && rest[1] != 'X') {
    return std::nullopt;
  }
  consumed = std::min<std::size_t>(rest.size(), 4);
  return rest[1] == ' ' ? MarkdownListMarker::TaskOpen : MarkdownListMarker::TaskDone;
}

}

std::string MarkdownDocument::BlockText(const MarkdownBlock& block) const {
  std::string joined;
  for (std::uint32_t i = 0; i < block.line_count; ++i) {
    if (i > 0) {
      joined.push_back('\n');
    }
    joined.append(text.LineText(text.lines[block.first_line + i]));
  }
  return joined;
}

void MarkdownDocument::Clear() {
  text.Clear();
  blocks.clear();
  alignments.clear();
}

void MarkdownBlockParser::Parse(std::string_view source, MarkdownDocument& out) {
  out.Clear();
  if (out.text.text.capacity() < source.size()) {
    out.text.text.reserve(source.size());
  }
  out_ = &out;
  line_number_ = 0;
  containers_.clear();
  list_runs_.clear();
  pending_marker_ = MarkdownListMarker::None;
  pending_ordinal_ = 0;
  item_fresh_ = false;
  leaf_ = Leaf::None;
  pending_code_blanks_ = 0;
  paragraph_.clear();
  paragraph_breaks_.clear();
  std::size_t start = 0;
  ParseFrontMatter(source, start);
  while (start < source.size()) {
    std::string_view line = NextLine(source, start);
    typed_line_ = line;
    const std::size_t indent_end = line.find_first_not_of(" \t");
    if (line.substr(0, indent_end).find('\t') != std::string_view::npos) {
      expanded_.clear();
      for (std::size_t i = 0; i < line.size() && i != indent_end; ++i) {
        if (line[i] == '\t') {
          expanded_.append(kTabStop - expanded_.size() % kTabStop, ' ');
        } else {
          expanded_.push_back(' ');
        }
      }
      if (indent_end != std::string_view::npos) {
        expanded_.append(line.substr(indent_end));
      }
      line = expanded_;
    }
    line_columns_ = line.size();
    ParseLine(line);
    ++line_number_;
  }
  CloseContainersFrom(0);
  out_ = nullptr;
}

void MarkdownBlockParser::ParseFrontMatter(std::string_view source, std::size_t& start) {
  std::size_t cursor = 0;
  if (source.empty() || !IsFrontMatterFence(NextLine(source, cursor))) {
    return;
  }
  const std::size_t body_start = cursor;
  std::size_t lines = 1;
  bool closed = false;
  while (cursor < source.size()) {
    ++lines;
    if (ClosesFrontMatter(NextLine(source, cursor))) {
      closed = true;
      break;
    }
  }
  if (!closed) {
    return;
  }
  BeginBlock(MarkdownBlockKind::FrontMatter);
  fences_.Begin({});
  std::size_t body = body_start;
  for (std::size_t i = 1; i + 1 < lines; ++i) {
    BeginLine(MarkdownLineKind::Code);
    fences_.Line(NextLine(source, body), out_->text);
    EndLine();
  }
  out_->blocks.back().source_last = static_cast<std::uint32_t>(lines - 1);
  EndBlock();
  start = cursor;
  line_number_ = static_cast<std::uint32_t>(lines);
}

void MarkdownBlockParser::ParseLine(std::string_view line) {
  std::string_view rest = line;
  std::size_t matched = 0;
  for (const Container& container : containers_) {
    if (container.kind == ContainerKind::Quote) {
      const std::size_t spaces = LeadingSpaces(rest);
      if (spaces > 3 || spaces >= rest.size() || rest[spaces] != '>') {
        break;
      }
      rest.remove_prefix(spaces + 1);
      if (rest.starts_with(' ')) {
        rest.remove_prefix(1);
      }
    } else if (IsBlank(rest)) {
      rest = {};
    } else if (LeadingSpaces(rest) >= container.content_indent) {
      rest.remove_prefix(container.content_indent);
    } else {
      break;
    }
    ++matched;
  }
  if (leaf_ == Leaf::Fence) {
    if (matched == containers_.size()) {
      ContinueFence(rest);
      return;
    }
    CloseContainersFrom(matched);
  }
  if (matched < containers_.size()) {
    if (leaf_ == Leaf::Paragraph && !StartsNonParagraphBlock(rest)) {
      AddParagraphLine(rest);
      return;
    }
    CloseContainersFrom(matched);
  }
  OpenContainers(rest);
  ParseLeaf(rest);
}

std::string_view MarkdownBlockParser::AsTyped(std::string_view rest) {
  const std::size_t consumed = line_columns_ - rest.size();
  std::size_t column = 0;
  std::size_t at = 0;
  for (; at < typed_line_.size() && column < consumed; ++at) {
    if (typed_line_[at] == '\t') {
      column += kTabStop - column % kTabStop;
    } else if (typed_line_[at] == ' ') {
      ++column;
    } else {
      return rest;
    }
  }
  if (column == consumed) {
    return typed_line_.substr(at);
  }
  code_line_.assign(column - consumed, ' ');
  code_line_.append(typed_line_.substr(at));
  return code_line_;
}

void MarkdownBlockParser::ContinueFence(std::string_view rest) {
  const Fence open{.marker = fence_marker_, .length = fence_length_, .indent = fence_indent_};
  if (ClosesFence(rest, open)) {
    out_->blocks[open_block_].source_last = line_number_;
    CloseLeaf();
    return;
  }
  const std::size_t strip = std::min(fence_indent_, LeadingSpaces(rest));
  BeginLine(MarkdownLineKind::Code);
  fences_.Line(AsTyped(rest.substr(strip)), out_->text);
  EndLine();
  out_->blocks[open_block_].source_last = line_number_;
}

bool MarkdownBlockParser::StartsNonParagraphBlock(std::string_view rest) const {
  if (IsBlank(rest)) {
    return true;
  }
  const std::size_t spaces = LeadingSpaces(rest);
  if (spaces > 3) {
    return false;
  }
  if (rest[spaces] == '>' || ParseFence(rest).has_value() || ParseAtxHeading(rest).has_value() ||
      IsThematicBreak(rest)) {
    return true;
  }
  return ParseListMarker(rest).has_value();
}

void MarkdownBlockParser::OpenContainers(std::string_view& rest) {
  while (containers_.size() < kMaxNesting) {
    const std::size_t spaces = LeadingSpaces(rest);
    if (spaces <= 3 && spaces < rest.size() && rest[spaces] == '>') {
      CloseLeaf();
      list_runs_.resize(std::min(list_runs_.size(), containers_.size()));
      containers_.push_back(Container{.kind = ContainerKind::Quote, .start_line = line_number_});
      rest.remove_prefix(spaces + 1);
      if (rest.starts_with(' ')) {
        rest.remove_prefix(1);
      }
      continue;
    }
    if (spaces > 3 || IsThematicBreak(rest)) {
      return;
    }
    const std::optional<ListMarker> marker = ParseListMarker(rest);
    if (!marker.has_value()) {
      return;
    }
    const bool empty_item = IsBlank(rest.substr(std::min(marker->content_offset, rest.size())));
    if (leaf_ == Leaf::Paragraph && (empty_item || (marker->ordered && marker->ordinal != 1))) {
      return;
    }
    CloseLeaf();
    const std::size_t position = containers_.size();
    if (list_runs_.size() <= position) {
      list_runs_.resize(position + 1);
    }
    ListRun& run = list_runs_[position];
    std::uint32_t ordinal = marker->ordered ? marker->ordinal : 0;
    if (run.active && run.ordered == marker->ordered) {
      ordinal = run.next_ordinal;
    }
    run = ListRun{.active = true, .ordered = marker->ordered, .next_ordinal = ordinal + 1};
    list_runs_.resize(position + 1);
    containers_.push_back(
        Container{.kind = ContainerKind::Item, .content_indent = marker->content_offset, .start_line = line_number_});
    pending_marker_ = marker->ordered ? MarkdownListMarker::Ordered : MarkdownListMarker::Bullet;
    pending_ordinal_ = ordinal;
    item_fresh_ = true;
    rest.remove_prefix(std::min(marker->content_offset, rest.size()));
  }
}

void MarkdownBlockParser::ParseLeaf(std::string_view rest) {
  if (item_fresh_ && leaf_ == Leaf::None) {
    std::size_t consumed = 0;
    if (const std::optional<MarkdownListMarker> task = TaskMarker(rest, consumed)) {
      pending_marker_ = *task;
      rest = TrimLeft(rest.substr(consumed));
    }
  }
  if (IsBlank(rest)) {
    if (leaf_ == Leaf::IndentedCode) {
      ++pending_code_blanks_;
    } else if (leaf_ != Leaf::None) {
      CloseLeaf();
    }
    return;
  }
  const std::size_t spaces = LeadingSpaces(rest);
  if (leaf_ == Leaf::IndentedCode) {
    if (spaces >= kIndentedCodeColumns) {
      for (; pending_code_blanks_ > 0; --pending_code_blanks_) {
        BeginLine(MarkdownLineKind::Code);
        EndLine();
      }
      BeginLine(MarkdownLineKind::Code);
      fences_.Line(AsTyped(rest.substr(kIndentedCodeColumns)), out_->text);
      EndLine();
      out_->blocks[open_block_].source_last = line_number_;
      return;
    }
    CloseLeaf();
  }
  if (spaces <= 3) {
    if (const std::optional<Fence> fence = ParseFence(rest)) {
      CloseLeaf();
      BeginBlock(MarkdownBlockKind::Code);
      leaf_ = Leaf::Fence;
      fence_marker_ = fence->marker;
      fence_length_ = fence->length;
      fence_indent_ = fence->indent;
      fences_.Begin(FenceLanguageOf(fence->info));
      return;
    }
    if (const std::optional<AtxHeading> heading = ParseAtxHeading(rest)) {
      CloseLeaf();
      BeginBlock(MarkdownBlockKind::Heading).heading_level = static_cast<std::uint8_t>(heading->level);
      BeginLine(MarkdownLineKind::Heading);
      RenderInline(heading->title, MarkdownStyle::Text);
      EndLine();
      EndBlock();
      return;
    }
    if (leaf_ == Leaf::Paragraph && paragraph_breaks_.empty() && paragraph_first_ == paragraph_last_ &&
        TryOpenTable(rest)) {
      return;
    }
    if (leaf_ == Leaf::Paragraph && IsSetextUnderline(rest)) {
      const std::uint8_t level = TrimLeft(rest).front() == '=' ? 1 : 2;
      paragraph_last_ = line_number_;
      leaf_ = Leaf::None;
      FlushParagraph();
      MarkdownBlock& block = out_->blocks.back();
      block.kind = MarkdownBlockKind::Heading;
      block.heading_level = level;
      for (std::uint32_t i = 0; i < block.line_count; ++i) {
        out_->text.lines[block.first_line + i].kind = MarkdownLineKind::Heading;
      }
      return;
    }
    if (IsThematicBreak(rest)) {
      CloseLeaf();
      BeginBlock(MarkdownBlockKind::Rule);
      EndBlock();
      return;
    }
  }
  if (leaf_ == Leaf::Table) {
    AddTableRow(rest);
    return;
  }
  if (leaf_ == Leaf::None && spaces >= kIndentedCodeColumns) {
    BeginBlock(MarkdownBlockKind::Code);
    leaf_ = Leaf::IndentedCode;
    pending_code_blanks_ = 0;
    fences_.Begin({});
    BeginLine(MarkdownLineKind::Code);
    fences_.Line(AsTyped(rest.substr(kIndentedCodeColumns)), out_->text);
    EndLine();
    return;
  }
  if (leaf_ != Leaf::Paragraph) {
    CloseLeaf();
    leaf_ = Leaf::Paragraph;
    paragraph_.clear();
    paragraph_breaks_.clear();
    paragraph_first_ = line_number_;
  }
  AddParagraphLine(rest);
}

void MarkdownBlockParser::AddParagraphLine(std::string_view rest) {
  std::string_view body = TrimLeft(rest);
  const bool hard_break = body.ends_with("  ") || body.ends_with('\\');
  if (body.ends_with('\\')) {
    body.remove_suffix(1);
  }
  body = TrimRight(body);
  const bool after_break = !paragraph_breaks_.empty() && paragraph_breaks_.back() == paragraph_.size();
  if (!paragraph_.empty() && !after_break && !body.empty()) {
    paragraph_.push_back(' ');
  }
  paragraph_.append(body);
  paragraph_last_ = line_number_;
  if (hard_break) {
    paragraph_breaks_.push_back(static_cast<std::uint32_t>(paragraph_.size()));
  }
}

void MarkdownBlockParser::RenderCell(std::string_view cell) {
  constexpr std::string_view kEscapedPipe = "\\|";
  std::size_t escaped = cell.find(kEscapedPipe);
  if (escaped == std::string_view::npos) {
    RenderInline(cell, MarkdownStyle::Text);
    return;
  }
  cell_.clear();
  for (; escaped != std::string_view::npos; escaped = cell.find(kEscapedPipe)) {
    cell_.append(cell.substr(0, escaped)).push_back('|');
    cell.remove_prefix(escaped + kEscapedPipe.size());
  }
  cell_.append(cell);
  RenderInline(cell_, MarkdownStyle::Text);
}

bool MarkdownBlockParser::TryOpenTable(std::string_view delimiter_row) {
  if (delimiter_row.find('|') == std::string_view::npos) {
    return false;
  }
  SplitRow(delimiter_row, cells_);
  const auto first_align = static_cast<std::uint32_t>(out_->alignments.size());
  for (const std::string_view cell : cells_) {
    const std::optional<MarkdownAlign> align = DelimiterAlign(cell);
    if (!align.has_value()) {
      out_->alignments.resize(first_align);
      return false;
    }
    out_->alignments.push_back(*align);
  }
  const auto columns = static_cast<std::uint32_t>(cells_.size());
  SplitRow(paragraph_, cells_);
  if (cells_.size() != columns) {
    out_->alignments.resize(first_align);
    return false;
  }
  leaf_ = Leaf::None;
  MarkdownBlock& block = BeginBlock(MarkdownBlockKind::Table);
  block.source_first = paragraph_first_;
  block.columns = columns;
  block.first_align = first_align;
  leaf_ = Leaf::Table;
  for (const std::string_view cell : cells_) {
    BeginLine(MarkdownLineKind::Heading);
    RenderCell(cell);
    EndLine();
  }
  out_->blocks[open_block_].source_last = line_number_;
  paragraph_.clear();
  return true;
}

void MarkdownBlockParser::AddTableRow(std::string_view row) {
  SplitRow(row, cells_);
  const std::uint32_t columns = out_->blocks[open_block_].columns;
  if (cells_.size() > columns) {
    const std::string_view last = cells_[columns - 1];
    const std::string_view tail = cells_.back();
    cells_[columns - 1] = std::string_view(last.data(), static_cast<std::size_t>(tail.data() + tail.size() - last.data()));
  }
  for (std::uint32_t column = 0; column < columns; ++column) {
    BeginLine(MarkdownLineKind::Prose);
    if (column < cells_.size()) {
      RenderCell(cells_[column]);
    }
    EndLine();
  }
  out_->blocks[open_block_].source_last = line_number_;
}

void MarkdownBlockParser::CloseContainersFrom(std::size_t keep) {
  CloseLeaf();
  while (containers_.size() > keep) {
    if (containers_.back().kind == ContainerKind::Item && pending_marker_ != MarkdownListMarker::None) {
      MarkdownBlock& empty_item = BeginBlock(MarkdownBlockKind::Paragraph);
      empty_item.source_first = containers_.back().start_line;
      empty_item.source_last = containers_.back().start_line;
      EndBlock();
    }
    containers_.pop_back();
    list_runs_.resize(std::min(list_runs_.size(), containers_.size() + 1));
  }
}

void MarkdownBlockParser::CloseLeaf() {
  switch (leaf_) {
    case Leaf::None:
      return;
    case Leaf::Paragraph:
      leaf_ = Leaf::None;
      FlushParagraph();
      return;
    case Leaf::Fence:
    case Leaf::IndentedCode:
    case Leaf::Table:
      leaf_ = Leaf::None;
      pending_code_blanks_ = 0;
      EndBlock();
      return;
  }
}

void MarkdownBlockParser::FlushParagraph() {
  const auto links_before = static_cast<std::uint32_t>(out_->text.links.size());
  MarkdownBlock& block = BeginBlock(MarkdownBlockKind::Paragraph);
  block.source_first = paragraph_first_;
  block.source_last = paragraph_last_;
  const std::string_view text = paragraph_;
  std::size_t begin = 0;
  for (const std::uint32_t end : paragraph_breaks_) {
    if (end > begin) {
      BeginLine(MarkdownLineKind::Prose);
      RenderInline(text.substr(begin, end - begin), MarkdownStyle::Text);
      EndLine();
    }
    begin = end;
  }
  if (begin < text.size() || out_->text.lines.size() == block.first_line) {
    BeginLine(MarkdownLineKind::Prose);
    RenderInline(text.substr(begin), MarkdownStyle::Text);
    EndLine();
  }
  const MarkdownText& rendered = out_->text;
  const bool one_image_link = rendered.links.size() == links_before + 1 && rendered.links.back().image;
  if (one_image_link && paragraph_breaks_.empty() && text.starts_with("![") && text.ends_with(')')) {
    const MarkdownLine& line = rendered.lines.back();
    const std::uint32_t link = links_before + 1;
    const bool all_in_link =
        std::all_of(rendered.runs.begin() + line.first_run, rendered.runs.begin() + line.first_run + line.run_count,
                    [link](const MarkdownRun& run) { return run.link == link; });
    if (all_in_link) {
      out_->blocks[open_block_].kind = MarkdownBlockKind::Image;
      out_->blocks[open_block_].image = link;
    }
  }
  EndBlock();
  paragraph_.clear();
  paragraph_breaks_.clear();
}

MarkdownBlock& MarkdownBlockParser::BeginBlock(MarkdownBlockKind kind) {
  MarkdownBlock block{.kind = kind,
                      .marker = pending_marker_,
                      .ordinal = pending_ordinal_,
                      .first_line = static_cast<std::uint32_t>(out_->text.lines.size()),
                      .source_first = line_number_,
                      .source_last = line_number_};
  for (const Container& container : containers_) {
    if (container.kind == ContainerKind::Quote) {
      ++block.quote_depth;
    } else {
      ++block.list_depth;
    }
  }
  pending_marker_ = MarkdownListMarker::None;
  pending_ordinal_ = 0;
  item_fresh_ = false;
  list_runs_.resize(std::min(list_runs_.size(), containers_.size()));
  open_block_ = out_->blocks.size();
  out_->blocks.push_back(block);
  return out_->blocks.back();
}

void MarkdownBlockParser::EndBlock() {
  MarkdownBlock& block = out_->blocks[open_block_];
  block.line_count = static_cast<std::uint32_t>(out_->text.lines.size()) - block.first_line;
}

void MarkdownBlockParser::BeginLine(MarkdownLineKind kind) {
  out_->text.lines.push_back(
      MarkdownLine{.first_run = static_cast<std::uint32_t>(out_->text.runs.size()), .kind = kind});
}

void MarkdownBlockParser::EndLine() {
  MarkdownLine& line = out_->text.lines.back();
  line.run_count = static_cast<std::uint32_t>(out_->text.runs.size()) - line.first_run;
}

void MarkdownBlockParser::RenderInline(std::string_view text, MarkdownStyle style) {
  inline_.Render(text, style, out_->text, MarkdownInlineRenderer::Options{.decode_entities = false, .track_links = true});
}

}
