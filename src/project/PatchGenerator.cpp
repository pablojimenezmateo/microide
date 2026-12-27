#include "project/PatchGenerator.h"


#include <algorithm>
#include <functional>
#include <limits>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::project {

namespace {

using compare::CompareRow;
using compare::CompareRowKind;

std::string QuoteGitHeaderPath(std::string_view prefix, std::string_view path) {
  std::string combined;
  combined.reserve(prefix.size() + path.size());
  combined.append(prefix);
  combined.append(path);

  const auto needs_escape = [](unsigned char byte) {
    return byte < 0x20 || byte == 0x7f || byte == '"' || byte == '\\' || byte >= 0x80;
  };

  bool needs_quoting = false;
  for (const char raw : combined) {
    if (needs_escape(static_cast<unsigned char>(raw))) {
      needs_quoting = true;
      break;
    }
  }
  if (!needs_quoting) {
    return combined;
  }

  std::string out;
  out.reserve(combined.size() + 2);
  out.push_back('"');
  for (const char raw : combined) {
    const unsigned char byte = static_cast<unsigned char>(raw);
    switch (byte) {
      case '\a': out += "\\a"; break;
      case '\b': out += "\\b"; break;
      case '\t': out += "\\t"; break;
      case '\n': out += "\\n"; break;
      case '\v': out += "\\v"; break;
      case '\f': out += "\\f"; break;
      case '\r': out += "\\r"; break;
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      default:
        if (byte < 0x20 || byte == 0x7f || byte >= 0x80) {
          out.push_back('\\');
          out.push_back(static_cast<char>('0' + ((byte >> 6) & 0x7)));
          out.push_back(static_cast<char>('0' + ((byte >> 3) & 0x7)));
          out.push_back(static_cast<char>('0' + (byte & 0x7)));
        } else {
          out.push_back(raw);
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

constexpr std::string_view kNoNewlineMarker = "\\ No newline at end of file\n";

std::size_t ExpandRangeStart(const compare::CompareModel& model,
                             std::size_t start_row,
                             std::size_t context_lines) {
  std::size_t context_remaining = context_lines;
  while (start_row > 0 && context_remaining > 0) {
    const CompareRow& row = model.rows[start_row - 1];
    if (row.kind != CompareRowKind::Unchanged) {
      break;
    }
    --start_row;
    --context_remaining;
  }
  return start_row;
}

std::size_t ExpandRangeEnd(const compare::CompareModel& model,
                           std::size_t end_row,
                           std::size_t context_lines) {
  std::size_t context_remaining = context_lines;
  while (end_row + 1 < model.rows.size() && context_remaining > 0) {
    const CompareRow& row = model.rows[end_row + 1];
    if (row.kind != CompareRowKind::Unchanged) {
      break;
    }
    ++end_row;
    --context_remaining;
  }
  return end_row;
}

constexpr std::string_view kLoneCarriageReturn = "\r";

struct SourceLine {
  std::string_view text;
  std::string_view terminator;
  std::size_t offset = 0;

  std::size_t end() const { return offset + text.size() + terminator.size(); }
  bool LeavesItsGitLineOpen() const { return terminator == kLoneCarriageReturn; }
};

std::string_view TerminatorAt(std::string_view source, std::size_t offset) {
  const std::string_view rest = source.substr(offset);
  if (rest.starts_with("\r\n")) {
    return rest.substr(0, 2);
  }
  return rest.substr(0, rest.starts_with('\n') || rest.starts_with('\r') ? 1 : 0);
}

bool HasSide(const CompareRow& row, bool right_side) {
  return (right_side ? row.right_line : row.left_line) > 0;
}

std::optional<SourceLine> SourceLineOf(const compare::CompareModel& model, const CompareRow& row, bool right_side) {
  const std::string_view source = right_side ? *model.right_source : *model.left_source;
  const std::string_view text = right_side ? row.right_text : row.left_text;
  const std::less<const char*> before;
  const bool inside = text.data() != nullptr && !before(text.data(), source.data()) &&
                      !before(source.data() + source.size(), text.data() + text.size());
  if (!inside) {
    return text.empty() ? std::optional<SourceLine>(SourceLine{.offset = source.size()}) : std::nullopt;
  }
  const auto offset = static_cast<std::size_t>(text.data() - source.data());
  return SourceLine{.text = text, .terminator = TerminatorAt(source, offset + text.size()), .offset = offset};
}

bool GitLineIsOpenBefore(const compare::CompareModel& model, std::size_t row, bool right_side) {
  while (row-- > 0) {
    if (HasSide(model.rows[row], right_side)) {
      const std::optional<SourceLine> line = SourceLineOf(model, model.rows[row], right_side);
      return line.has_value() && line->LeavesItsGitLineOpen();
    }
  }
  return false;
}

std::size_t SideOffsetAtRow(const compare::CompareModel& model, std::size_t row, bool right_side) {
  for (; row < model.rows.size(); ++row) {
    if (HasSide(model.rows[row], right_side)) {
      if (const std::optional<SourceLine> line = SourceLineOf(model, model.rows[row], right_side)) {
        return line->offset;
      }
    }
  }
  return (right_side ? *model.right_source : *model.left_source).size();
}

int GitLinesBefore(std::string_view source, std::size_t offset) {
  return static_cast<int>(std::ranges::count(source.substr(0, offset), '\n'));
}

struct PatchBodyLine {
  char prefix = ' ';
  std::string_view text;
  bool no_newline_after = false;
};

struct PatchBody {
  std::vector<PatchBodyLine> lines;
  int old_count = 0;
  int new_count = 0;
  bool has_change = false;

  void Append(char prefix, std::string_view bytes) {
    while (!bytes.empty()) {
      const std::size_t newline = bytes.find('\n');
      const bool unterminated = newline == std::string_view::npos;
      lines.push_back(PatchBodyLine{prefix, bytes.substr(0, newline), unterminated});
      bytes.remove_prefix(unterminated ? bytes.size() : newline + 1);
      old_count += prefix != '+' ? 1 : 0;
      new_count += prefix != '-' ? 1 : 0;
      has_change = has_change || prefix != ' ';
    }
  }
};

struct PendingGitLines {
  std::string_view source;
  std::size_t begin = std::string_view::npos;
  std::size_t end = 0;
  bool open = false;

  void Take(const SourceLine& line) {
    if (begin == std::string_view::npos) {
      begin = line.offset;
    }
    end = line.end();
    open = line.LeavesItsGitLineOpen();
  }
  std::string_view bytes() const {
    return begin == std::string_view::npos ? std::string_view() : source.substr(begin, end - begin);
  }
  void Clear() {
    begin = std::string_view::npos;
    open = false;
  }
};

struct PatchContext {
  std::size_t before = 0;
  std::size_t after = 0;
};

std::optional<std::string> BuildUnifiedPatch(const compare::CompareModel& model,
                                             const std::filesystem::path& relative_path,
                                             std::size_t start_row,
                                             std::size_t end_row,
                                             const PatchGenerationOptions& options,
                                             PatchContext context) {
  if (model.rows.empty() || start_row >= model.rows.size()) {
    return std::nullopt;
  }
  end_row = std::min(end_row, model.rows.size() - 1);
  start_row = ExpandRangeStart(model, start_row, context.before);
  end_row = ExpandRangeEnd(model, end_row, context.after);
  while (start_row > 0 &&
         (GitLineIsOpenBefore(model, start_row, false) || GitLineIsOpenBefore(model, start_row, true))) {
    --start_row;
  }

  PatchBody body;
  PendingGitLines old_side{.source = *model.left_source};
  PendingGitLines new_side{.source = *model.right_source};
  bool every_row_unchanged = true;
  std::size_t pending_rows = 0;
  const auto flush = [&] {
    const std::string_view old_bytes = old_side.bytes();
    const std::string_view new_bytes = new_side.bytes();
    const bool differs_by_line_ending_only =
        pending_rows == 1 && old_bytes.ends_with('\n') && new_bytes.ends_with('\n');
    if (every_row_unchanged && (old_bytes == new_bytes || differs_by_line_ending_only)) {
      body.Append(' ', options.applied_in_reverse ? new_bytes : old_bytes);
    } else {
      body.Append('-', old_bytes);
      body.Append('+', new_bytes);
    }
    old_side.Clear();
    new_side.Clear();
    every_row_unchanged = true;
    pending_rows = 0;
  };
  for (std::size_t row = start_row;
       row < model.rows.size() && (row <= end_row || old_side.open || new_side.open); ++row) {
    const CompareRow& compare_row = model.rows[row];
    for (const bool right_side : {false, true}) {
      if (!HasSide(compare_row, right_side)) {
        continue;
      }
      const std::optional<SourceLine> line = SourceLineOf(model, compare_row, right_side);
      if (!line.has_value()) {
        return std::nullopt;
      }
      (right_side ? new_side : old_side).Take(*line);
    }
    every_row_unchanged = every_row_unchanged && compare_row.kind == CompareRowKind::Unchanged;
    ++pending_rows;
    if (!old_side.open && !new_side.open) {
      flush();
    }
  }
  flush();
  if (!body.has_change) {
    return std::nullopt;
  }

  const int old_lines_before = GitLinesBefore(*model.left_source, SideOffsetAtRow(model, start_row, false));
  const int new_lines_before = GitLinesBefore(*model.right_source, SideOffsetAtRow(model, start_row, true));
  const int old_range_start = old_lines_before + (body.old_count > 0 ? 1 : 0);
  const int new_range_start = new_lines_before + (body.new_count > 0 ? 1 : 0);

  const std::string path = relative_path.generic_string();
  const std::string a_path = QuoteGitHeaderPath("a/", path);
  const std::string b_path = QuoteGitHeaderPath("b/", path);

  std::ostringstream stream;
  stream << "diff --git " << a_path << ' ' << b_path << '\n';
  if (model.left_absent && !model.right_absent) {
    stream << "new file mode " << options.added_file_mode << '\n';
    stream << "--- /dev/null\n";
    stream << "+++ " << b_path << '\n';
  } else if (!model.left_absent && model.right_absent) {
    stream << "deleted file mode " << options.deleted_file_mode << '\n';
    stream << "--- " << a_path << '\n';
    stream << "+++ /dev/null\n";
  } else {
    stream << "--- " << a_path << '\n';
    stream << "+++ " << b_path << '\n';
  }
  stream << "@@ -" << old_range_start << ',' << body.old_count << " +" << new_range_start << ','
         << body.new_count << " @@\n";

  for (const PatchBodyLine& line : body.lines) {
    stream << line.prefix << line.text << '\n';
    if (line.no_newline_after) {
      stream << kNoNewlineMarker;
    }
    if (options.max_patch_bytes != 0 &&
        static_cast<std::size_t>(stream.tellp()) > options.max_patch_bytes) {
      return std::nullopt;
    }
  }
  return stream.str();
}

struct ChangedRows {
  std::size_t first = 0;
  std::size_t last = 0;
  bool any = false;
  bool any_outside = false;
};

ChangedRows ChangedRowsOf(const compare::CompareModel& model, std::size_t first_row, std::size_t last_row) {
  ChangedRows changed;
  for (std::size_t row = 0; row < model.rows.size(); ++row) {
    if (model.rows[row].kind == CompareRowKind::Unchanged) {
      continue;
    }
    if (row < first_row || row > last_row) {
      changed.any_outside = true;
      continue;
    }
    changed.first = changed.any ? changed.first : row;
    changed.last = row;
    changed.any = true;
  }
  return changed;
}

PatchContext ContextOnBothSides(const PatchGenerationOptions& options) {
  return PatchContext{.before = options.context_lines, .after = options.context_lines};
}

bool AGitLineStartsAmong(const compare::CompareModel& model, std::size_t first_row, std::size_t end_row) {
  for (std::size_t row = first_row; row < end_row; ++row) {
    if (!GitLineIsOpenBefore(model, row, false) && !GitLineIsOpenBefore(model, row, true)) {
      return true;
    }
  }
  return false;
}

PatchContext ContextShortOfOtherChanges(const compare::CompareModel& model,
                                        const ChangedRows& changed,
                                        std::size_t limit) {
  const std::size_t first_before = ExpandRangeStart(model, changed.first, limit);
  const std::size_t last_after = ExpandRangeEnd(model, changed.last, limit);
  const bool a_whole_line_before = AGitLineStartsAmong(model, first_before + 1, changed.first + 1);
  const bool a_whole_line_after = AGitLineStartsAmong(model, changed.last + 1, last_after + 1);
  return PatchContext{.before = a_whole_line_before ? changed.first - first_before : limit,
                      .after = a_whole_line_after ? last_after - changed.last : limit};
}

std::optional<std::string> PatchOfEveryChange(const compare::CompareModel& model,
                                              const std::filesystem::path& relative_path,
                                              const PatchGenerationOptions& options,
                                              PatchContext context) {
  const ChangedRows changed = ChangedRowsOf(model, 0, model.rows.size());
  return changed.any ? BuildUnifiedPatch(model, relative_path, changed.first, changed.last, options, context)
                     : std::nullopt;
}

struct TextLine {
  std::string_view text;
  std::string_view terminator;
};

std::string_view TerminatorToJoinOn(std::span<const TextLine> lines, std::size_t index) {
  for (std::size_t next = index; next < lines.size(); ++next) {
    if (!lines[next].terminator.empty()) {
      return lines[next].terminator;
    }
  }
  while (index-- > 0) {
    if (!lines[index].terminator.empty()) {
      return lines[index].terminator;
    }
  }
  return "\n";
}

std::string JoinLineText(std::span<const TextLine> lines, bool final_newline) {
  std::string out;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    out.append(lines[i].text);
    if (i + 1 < lines.size() || final_newline) {
      out.append(TerminatorToJoinOn(lines, i));
    }
  }
  return out;
}

std::optional<std::string> TextWithRowsTakenFromTheOtherSide(const compare::CompareModel& model,
                                                             std::size_t first_row,
                                                             std::size_t last_row,
                                                             bool kept_side_is_right) {
  std::vector<TextLine> lines;
  lines.reserve(model.rows.size());
  for (std::size_t row = 0; row < model.rows.size(); ++row) {
    const CompareRow& compare_row = model.rows[row];
    const bool taken = row >= first_row && row <= last_row && compare_row.kind != CompareRowKind::Unchanged;
    const bool side = taken ? !kept_side_is_right : kept_side_is_right;
    if (!HasSide(compare_row, side)) {
      continue;
    }
    const std::optional<SourceLine> line = SourceLineOf(model, compare_row, side);
    const std::optional<SourceLine> other =
        HasSide(compare_row, !side) ? SourceLineOf(model, compare_row, !side) : std::nullopt;
    if (!line.has_value()) {
      return std::nullopt;
    }
    lines.push_back(TextLine{line->text, line->terminator.empty() && other.has_value() ? other->terminator
                                                                                        : line->terminator});
  }
  return JoinLineText(lines, false);
}

std::optional<std::string> PatchOfRowsAlone(const compare::CompareModel& model,
                                            const std::filesystem::path& relative_path,
                                            const ChangedRows& changed,
                                            const PatchGenerationOptions& options) {
  const std::size_t first_row = changed.first;
  const std::size_t last_row = changed.last;
  const bool reverse = options.applied_in_reverse;
  const std::optional<std::string> composed = TextWithRowsTakenFromTheOtherSide(model, first_row, last_row, reverse);
  if (!composed.has_value()) {
    return std::nullopt;
  }
  const bool composed_exists = !composed->empty() || !(reverse ? model.left_absent : model.right_absent);
  compare::CompareBuildOptions build;
  build.refine_hunks = false;
  build.left_exists = reverse ? composed_exists : !model.left_absent;
  build.right_exists = reverse ? !model.right_absent : composed_exists;
  compare::CompareModel alone;
  compare::CompareTextBuffer composed_text = compare::MakeCompareText(*composed);
  (void)compare::BuildCompareModelInto(alone, reverse ? composed_text : model.left_source,
                                       reverse ? model.right_source : composed_text, build);
  return PatchOfEveryChange(alone, relative_path, options,
                            ContextShortOfOtherChanges(model, changed, options.context_lines));
}

std::optional<std::string> PatchOfRows(const compare::CompareModel& model,
                                       const std::filesystem::path& relative_path,
                                       std::size_t first_row,
                                       std::size_t last_row,
                                       const PatchGenerationOptions& options) {
  const ChangedRows changed = ChangedRowsOf(model, first_row, last_row);
  if (!changed.any) {
    return std::nullopt;
  }
  return changed.any_outside ? PatchOfRowsAlone(model, relative_path, changed, options)
                             : BuildUnifiedPatch(model, relative_path, changed.first, changed.last, options,
                                                 ContextOnBothSides(options));
}

struct LineText {
  std::vector<TextLine> lines;
  bool final_newline = false;
};

LineText SplitLineText(std::string_view text) {
  LineText out;
  out.final_newline = text.ends_with('\n');
  std::size_t start = 0;
  while (start < text.size()) {
    const std::size_t end = std::min(text.find_first_of("\r\n", start), text.size());
    const std::string_view terminator = TerminatorAt(text, end);
    out.lines.push_back(TextLine{text.substr(start, end - start), terminator});
    start = end + terminator.size();
  }
  if (!text.empty() && !out.lines.back().terminator.empty() && !out.final_newline) {
    out.lines.push_back(TextLine{});
  }
  return out;
}

void SideRangeForRows(const compare::CompareModel& model, std::size_t first_row,
                      std::size_t last_row, bool right_side, std::size_t& first,
                      std::size_t& last) {
  std::size_t previous = 0;
  for (std::size_t row = first_row; row-- > 0;) {
    const int line = right_side ? model.rows[row].right_line : model.rows[row].left_line;
    if (line > 0) {
      previous = static_cast<std::size_t>(line);
      break;
    }
  }
  std::size_t end = previous;
  for (std::size_t row = first_row; row <= last_row; ++row) {
    const int line = right_side ? model.rows[row].right_line : model.rows[row].left_line;
    if (line > 0) {
      end = std::max(end, static_cast<std::size_t>(line));
    }
  }
  first = previous + 1;
  last = end;
}

std::size_t IndexLineToInsertAfter(const compare::CompareModel& from_to_index,
                                   const compare::CompareModel& index_to_to,
                                   std::size_t from_first,
                                   std::size_t to_first) {
  std::vector<int> to_line_of(index_to_to.rows.size() + 1, 0);
  for (const CompareRow& row : index_to_to.rows) {
    if (row.kind == CompareRowKind::Unchanged) {
      to_line_of[static_cast<std::size_t>(row.left_line)] = row.right_line;
    }
  }
  const auto belongs_after = [&](int index_line) {
    return to_line_of[static_cast<std::size_t>(index_line)] >= static_cast<int>(to_first);
  };
  int after = 0;
  int next_kept = std::numeric_limits<int>::max();
  for (const CompareRow& row : from_to_index.rows) {
    if (row.left_line <= 0 || row.right_line <= 0) {
      continue;
    }
    if (row.left_line >= static_cast<int>(from_first)) {
      if (row.kind == CompareRowKind::Unchanged) {
        next_kept = std::min(next_kept, row.right_line);
      }
    } else if (row.kind == CompareRowKind::Unchanged || !belongs_after(row.right_line)) {
      after = std::max(after, row.right_line);
    }
  }
  for (const CompareRow& row : index_to_to.rows) {
    if (row.kind == CompareRowKind::Unchanged && row.left_line < next_kept && !belongs_after(row.left_line)) {
      after = std::max(after, row.left_line);
    }
  }
  return static_cast<std::size_t>(after);
}

bool MapRangeThroughDiff(const compare::CompareModel& diff, std::size_t first, std::size_t last,
                         std::size_t& to_first, std::size_t& to_last) {
  std::optional<std::size_t> lo;
  std::optional<std::size_t> hi;
  std::size_t seen = 0;
  for (const CompareRow& row : diff.rows) {
    if (row.left_line <= 0) {
      continue;
    }
    const auto line = static_cast<std::size_t>(row.left_line);
    if (line < first || line > last) {
      continue;
    }
    if (row.kind != CompareRowKind::Unchanged || row.right_line <= 0) {
      return false;
    }
    const auto to = static_cast<std::size_t>(row.right_line);
    lo = lo.has_value() ? std::min(*lo, to) : to;
    hi = hi.has_value() ? std::max(*hi, to) : to;
    ++seen;
  }
  if (!lo.has_value() || seen != last - first + 1 || *hi - *lo + 1 != seen) {
    return false;
  }
  to_first = *lo;
  to_last = *hi;
  return true;
}

}

PatchChangeSpan ChangeSpanForRows(const compare::CompareModel& model,
                                  std::size_t first_row,
                                  std::size_t last_row) {
  PatchChangeSpan span;
  if (model.rows.empty() || first_row >= model.rows.size()) {
    return span;
  }
  last_row = std::min(last_row, model.rows.size() - 1);
  SideRangeForRows(model, first_row, last_row, false, span.head_first,
                   span.head_last);
  SideRangeForRows(model, first_row, last_row, true, span.worktree_first,
                   span.worktree_last);
  span.covers_end = last_row + 1 >= model.rows.size();
  int last_left = 0;
  int last_right = 0;
  for (const CompareRow& row : model.rows) {
    last_left = std::max(last_left, row.left_line);
    last_right = std::max(last_right, row.right_line);
  }
  const bool left_phantom = !model.left_final_newline_missing;
  const bool right_phantom = !model.right_final_newline_missing;
  const auto clamp_to_real = [](std::size_t& first, std::size_t& last, int last_line,
                                bool phantom) {
    const std::size_t real = static_cast<std::size_t>(std::max(0, last_line)) -
                             ((phantom && last_line > 0) ? 1 : 0);
    first = std::min(first, real + 1);
    last = std::min(last, real);
  };
  clamp_to_real(span.head_first, span.head_last, last_left, left_phantom);
  clamp_to_real(span.worktree_first, span.worktree_last, last_right, right_phantom);
  return span;
}

StagingPatchOutcome BuildStagingPatch(std::string_view head_text,
                                      std::string_view current_index_text,
                                      std::string_view worktree_text,
                                      const PatchChangeSpan& span,
                                      bool stage,
                                      const std::filesystem::path& relative_path,
                                      bool head_exists,
                                      bool index_exists,
                                      bool worktree_exists,
                                      const PatchGenerationOptions& options) {
  StagingPatchOutcome outcome;
  const LineText head = SplitLineText(head_text);
  const LineText index = SplitLineText(current_index_text);
  const LineText worktree = SplitLineText(worktree_text);

  const LineText& from = stage ? head : worktree;
  const LineText& to = stage ? worktree : head;
  const std::size_t from_first = stage ? span.head_first : span.worktree_first;
  const std::size_t from_last = stage ? span.head_last : span.worktree_last;
  const std::size_t to_first = stage ? span.worktree_first : span.head_first;
  const std::size_t to_last = stage ? span.worktree_last : span.head_last;
  if (from_last + 1 < from_first || from_last > from.lines.size() || to_last + 1 < to_first ||
      to_last > to.lines.size()) {
    outcome.span_not_intact = true;
    return outcome;
  }

  const std::string from_joined = JoinLineText(from.lines, from.final_newline);
  const std::string index_joined = JoinLineText(index.lines, index.final_newline);
  compare::CompareBuildOptions lines_only;
  lines_only.refine_hunks = false;
  const compare::CompareModel from_to_index =
      compare::BuildCompareModel(from_joined, index_joined, lines_only);
  std::size_t index_first = 0;
  std::size_t index_last = 0;
  if (from_last + 1 == from_first) {
    index_last = IndexLineToInsertAfter(
        from_to_index,
        compare::BuildCompareModel(index_joined, JoinLineText(to.lines, to.final_newline), lines_only),
        from_first, to_first);
    index_first = index_last + 1;
  } else if (!MapRangeThroughDiff(from_to_index, from_first, from_last, index_first, index_last)) {
    outcome.span_not_intact = true;
    return outcome;
  }

  std::vector<TextLine> desired;
  desired.reserve(index.lines.size() + (to_last + 1 - to_first));
  for (std::size_t i = 1; i < index_first; ++i) {
    desired.push_back(index.lines[i - 1]);
  }
  if (!desired.empty() && desired.back().terminator.empty() && to_first > 1) {
    desired.back().terminator = to.lines[to_first - 2].terminator;
  }
  for (std::size_t i = to_first; i <= to_last; ++i) {
    desired.push_back(to.lines[i - 1]);
  }
  if (to_last >= to_first && desired.back().terminator.empty() && index_last > 0) {
    desired.back().terminator = index.lines[index_last - 1].terminator;
  }
  for (std::size_t i = index_last + 1; i <= index.lines.size(); ++i) {
    desired.push_back(index.lines[i - 1]);
  }
  if (span.covers_end && !desired.empty() && !to.lines.empty()) {
    desired.back().terminator = to.lines.back().terminator;
  }
  const bool desired_ends_terminated = !desired.empty() && !desired.back().terminator.empty();
  const std::string desired_joined = JoinLineText(desired, desired_ends_terminated);
  if (desired_joined == index_joined) {
    outcome.already_applied = true;
    return outcome;
  }

  compare::CompareBuildOptions existence;
  existence.refine_hunks = false;
  existence.left_exists = index_exists;
  existence.right_exists =
      !desired_joined.empty() || (stage ? worktree_exists : head_exists);
  const compare::CompareModel index_to_desired =
      compare::BuildCompareModel(index_joined, desired_joined, existence);
  if (!ChangedRowsOf(index_to_desired, 0, index_to_desired.rows.size()).any) {
    outcome.already_applied = true;
    return outcome;
  }
  outcome.patch = PatchOfEveryChange(index_to_desired, relative_path, options, ContextOnBothSides(options));
  return outcome;
}

PatchGenerationOptions PatchOptionsFor(PatchOperationKind operation) {
  return PatchGenerationOptions{.applied_in_reverse = PatchOperationReversesPatch(operation)};
}

std::optional<std::string> GenerateComparePatch(const compare::CompareModel& model,
                                                const std::filesystem::path& relative_path,
                                                const int hunk_index,
                                                const PatchGenerationOptions& options) {
  if (hunk_index < 0 || static_cast<std::size_t>(hunk_index) >= model.hunks.size()) {
    return std::nullopt;
  }
  const compare::CompareHunk& hunk = model.hunks[static_cast<std::size_t>(hunk_index)];
  return PatchOfRows(model, relative_path, static_cast<std::size_t>(std::max(0, hunk.start_row)),
                     static_cast<std::size_t>(std::max(0, hunk.end_row)), options);
}

std::optional<std::string> GenerateComparePatchForRows(
    const compare::CompareModel& model,
    const std::filesystem::path& relative_path,
    std::size_t first_model_row,
    std::size_t last_model_row,
    const PatchGenerationOptions& options) {
  if (first_model_row > last_model_row || model.rows.empty()) {
    return std::nullopt;
  }
  last_model_row = std::min(last_model_row, model.rows.size() - 1);
  first_model_row = std::min(first_model_row, last_model_row);
  return PatchOfRows(model, relative_path, first_model_row, last_model_row, options);
}

std::optional<PatchLineSelection> PatchLineSelectionFromModelRows(
    const compare::CompareModel& model,
    std::size_t first_model_row,
    std::size_t last_model_row) {
  if (model.rows.empty() || first_model_row >= model.rows.size()) {
    return std::nullopt;
  }
  last_model_row = std::min(last_model_row, model.rows.size() - 1);
  first_model_row = std::min(first_model_row, last_model_row);
  return PatchLineSelection{
      .first_model_row = first_model_row,
      .last_model_row = last_model_row,
  };
}

bool PatchLineSelectionHasChanges(const compare::CompareModel& model,
                                  const PatchLineSelection& selection) {
  if (selection.first_model_row >= model.rows.size()) {
    return false;
  }
  const std::size_t last =
      std::min(selection.last_model_row, model.rows.size() - 1);
  for (std::size_t row = selection.first_model_row; row <= last; ++row) {
    if (model.rows[row].kind != CompareRowKind::Unchanged) {
      return true;
    }
  }
  return false;
}

}
