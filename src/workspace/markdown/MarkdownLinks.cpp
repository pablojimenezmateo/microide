#include "workspace/markdown/MarkdownLinks.h"

#include <algorithm>
#include <array>
#include <system_error>
#include <vector>

#include "util/Hex.h"
#include "util/Parse.h"
#include "util/StringUtil.h"
#include "util/TextFileIO.h"
#include "workspace/markdown/MarkdownLayout.h"

namespace microide::workspace {

namespace {

constexpr std::size_t kTextSniffBytes = 64u * 1024;
constexpr std::array<std::string_view, 3> kWebPrefixes = {"http://", "https://", "mailto:"};
constexpr std::array<std::string_view, 14> kLauncherExtensions = {
    ".desktop", ".appimage", ".exe", ".msi", ".com", ".bat", ".cmd", ".scr",
    ".jar", ".run", ".deb", ".rpm", ".flatpakref", ".snap"};

bool StartsWithFolded(std::string_view text, std::string_view prefix) {
  return text.size() >= prefix.size() &&
         std::equal(prefix.begin(), prefix.end(), text.begin(),
                    [](char p, char c) { return p == util::ToLowerAsciiChar(c); });
}

bool AllDigits(std::string_view text) {
  return !text.empty() && std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

std::optional<int> PositiveNumber(std::string_view text) {
  if (!AllDigits(text)) {
    return std::nullopt;
  }
  const std::optional<int> value = util::ParseInt(text);
  return value.has_value() && *value > 0 ? value : std::nullopt;
}

void TakeLineSuffix(std::string_view& path, MarkdownLinkTarget& target) {
  const std::size_t last = path.rfind(':');
  if (last == std::string_view::npos) {
    return;
  }
  const std::optional<int> tail = PositiveNumber(path.substr(last + 1));
  if (!tail.has_value()) {
    return;
  }
  const std::string_view head = path.substr(0, last);
  const std::size_t previous = head.rfind(':');
  if (previous != std::string_view::npos) {
    if (const std::optional<int> line = PositiveNumber(head.substr(previous + 1)); line.has_value()) {
      target.line = *line;
      target.column = *tail;
      path = head.substr(0, previous);
      return;
    }
  }
  target.line = *tail;
  path = head;
}

bool IsTextFile(const std::filesystem::path& path) {
  return util::SniffTextFile(path, kTextSniffBytes) == util::TextFileReadStatus::Ok;
}

bool StartsAProgram(const std::filesystem::path& path) {
  std::error_code error;
  const std::filesystem::perms perms = std::filesystem::status(path, error).permissions();
  constexpr std::filesystem::perms kAnyExecute =
      std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec | std::filesystem::perms::others_exec;
  if (error || (perms & kAnyExecute) != std::filesystem::perms::none) {
    return true;
  }
  const std::string extension = path.extension().string();
  return std::any_of(kLauncherExtensions.begin(), kLauncherExtensions.end(),
                     [&](std::string_view launcher) { return StartsWithFolded(extension, launcher) && extension.size() == launcher.size(); });
}

bool Exists(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::exists(path, error) && !error;
}

std::string_view TreeName(MarkdownTreeKind tree) {
  switch (tree) {
    case MarkdownTreeKind::Notes:
      return "the notes";
    case MarkdownTreeKind::Project:
      return "the project";
    case MarkdownTreeKind::Folder:
      break;
  }
  return "the document's folder";
}


struct Span {
  std::size_t begin = 0;
  std::size_t end = 0;
};

std::vector<Span> CodeSpans(std::string_view line) {
  std::vector<Span> spans;
  std::size_t at = 0;
  while ((at = line.find('`', at)) != std::string_view::npos) {
    const std::size_t run_end = line.find_first_not_of('`', at);
    const std::size_t run = (run_end == std::string_view::npos ? line.size() : run_end) - at;
    std::size_t search = at + run;
    std::optional<std::size_t> close;
    while ((search = line.find('`', search)) != std::string_view::npos) {
      const std::size_t close_end = line.find_first_not_of('`', search);
      const std::size_t close_run = (close_end == std::string_view::npos ? line.size() : close_end) - search;
      if (close_run == run) {
        close = search + close_run;
        break;
      }
      search += close_run;
    }
    if (!close.has_value()) {
      at += run;
      continue;
    }
    spans.push_back(Span{at, *close});
    at = *close;
  }
  return spans;
}

bool InCode(const std::vector<Span>& code, std::size_t at) {
  return std::any_of(code.begin(), code.end(), [&](const Span& span) { return at >= span.begin && at < span.end; });
}

bool Escaped(std::string_view line, std::size_t at) {
  std::size_t slashes = 0;
  while (at > slashes && line[at - slashes - 1] == '\\') {
    ++slashes;
  }
  return slashes % 2 == 1;
}

std::optional<std::size_t> OpeningBracketOf(std::string_view line, std::size_t close, const std::vector<Span>& code) {
  int depth = 0;
  for (std::size_t at = close; at-- > 0;) {
    if (InCode(code, at) || Escaped(line, at)) {
      continue;
    }
    if (line[at] == ']') {
      ++depth;
    } else if (line[at] == '[') {
      if (depth == 0) {
        return at > 0 && line[at - 1] == '!' && !Escaped(line, at - 1) ? at - 1 : at;
      }
      --depth;
    }
  }
  return std::nullopt;
}

struct ParsedDestination {
  std::string_view text;
  std::size_t end = 0;
};

std::optional<ParsedDestination> InlineDestination(std::string_view line, std::size_t open_paren) {
  std::size_t at = open_paren + 1;
  while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) {
    ++at;
  }
  if (at < line.size() && line[at] == '<') {
    const std::size_t close = line.find('>', at + 1);
    if (close == std::string_view::npos) {
      return std::nullopt;
    }
    const std::size_t paren = line.find(')', close + 1);
    if (paren == std::string_view::npos) {
      return std::nullopt;
    }
    return ParsedDestination{line.substr(at + 1, close - at - 1), paren + 1};
  }
  const std::size_t start = at;
  int depth = 0;
  for (; at < line.size(); ++at) {
    const char c = line[at];
    if (c == '\\' && at + 1 < line.size()) {
      ++at;
    } else if (c == '(') {
      ++depth;
    } else if (c == ')') {
      if (depth == 0) {
        break;
      }
      --depth;
    } else if (c == ' ' || c == '\t') {
      break;
    }
  }
  const std::string_view text = line.substr(start, at - start);
  const std::size_t paren = line.find(')', at);
  if (paren == std::string_view::npos) {
    return std::nullopt;
  }
  return ParsedDestination{text, paren + 1};
}

bool IsUrlEnd(char c) { return c == ' ' || c == '\t' || c == '<' || c == '>' || c == '"' || c == '`'; }

std::size_t TrimUrlTail(std::string_view line, std::size_t begin, std::size_t end) {
  while (end > begin) {
    const char last = line[end - 1];
    if (last == '.' || last == ',' || last == ':' || last == ';' || last == '!' || last == '?' || last == '\'' ||
        last == '*' || last == '_' || last == '~') {
      --end;
      continue;
    }
    if (last == ')') {
      const std::string_view url = line.substr(begin, end - begin);
      if (std::count(url.begin(), url.end(), ')') > std::count(url.begin(), url.end(), '(')) {
        --end;
        continue;
      }
    }
    break;
  }
  return end;
}

std::optional<MarkdownSourceLink> InlineLinkAt(std::string_view line, std::size_t column,
                                               const std::vector<Span>& code) {
  std::size_t search = 0;
  while ((search = line.find("](", search)) != std::string_view::npos) {
    const std::size_t close_bracket = search;
    search += 2;
    if (InCode(code, close_bracket) || Escaped(line, close_bracket)) {
      continue;
    }
    const std::optional<std::size_t> open = OpeningBracketOf(line, close_bracket, code);
    const std::optional<ParsedDestination> destination = InlineDestination(line, close_bracket + 1);
    if (!open.has_value() || !destination.has_value()) {
      continue;
    }
    if (column >= *open && column < destination->end) {
      return MarkdownSourceLink{*open, destination->end, std::string(destination->text)};
    }
  }
  return std::nullopt;
}

std::optional<MarkdownSourceLink> AutolinkAt(std::string_view line, std::size_t column, const std::vector<Span>& code) {
  std::size_t search = 0;
  while ((search = line.find('<', search)) != std::string_view::npos) {
    const std::size_t open = search++;
    const std::size_t close = line.find('>', open + 1);
    if (close == std::string_view::npos || InCode(code, open) || Escaped(line, open)) {
      continue;
    }
    const std::string_view inner = line.substr(open + 1, close - open - 1);
    if (inner.empty() || inner.find_first_of(" \t<") != std::string_view::npos) {
      continue;
    }
    if (column < open || column > close) {
      continue;
    }
    if (HasUriScheme(inner)) {
      return MarkdownSourceLink{open, close + 1, std::string(inner)};
    }
    if (inner.find('@') != std::string_view::npos && inner.find('/') == std::string_view::npos) {
      return MarkdownSourceLink{open, close + 1, "mailto:" + std::string(inner)};
    }
  }
  return std::nullopt;
}

std::optional<MarkdownSourceLink> BareUrlAt(std::string_view line, std::size_t column, const std::vector<Span>& code) {
  for (const std::string_view prefix : kWebPrefixes) {
    for (std::size_t at = 0; at + prefix.size() <= line.size(); ++at) {
      if (!StartsWithFolded(line.substr(at), prefix) || (at > 0 && util::IsAsciiAlnum(static_cast<unsigned char>(line[at - 1]))) ||
          InCode(code, at)) {
        continue;
      }
      std::size_t end = at + prefix.size();
      while (end < line.size() && !IsUrlEnd(line[end])) {
        ++end;
      }
      end = TrimUrlTail(line, at, end);
      if (end > at + prefix.size() && column >= at && column < end) {
        return MarkdownSourceLink{at, end, std::string(line.substr(at, end - at))};
      }
      at = end;
    }
  }
  return std::nullopt;
}

std::optional<MarkdownSourceLink> ReferenceDefinitionAt(std::string_view line) {
  std::size_t at = 0;
  while (at < line.size() && at < 3 && line[at] == ' ') {
    ++at;
  }
  if (at >= line.size() || line[at] != '[' || (at + 1 < line.size() && line[at + 1] == '^')) {
    return std::nullopt;
  }
  const std::size_t close = line.find("]:", at + 1);
  if (close == std::string_view::npos || close == at + 1) {
    return std::nullopt;
  }
  std::size_t start = close + 2;
  while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) {
    ++start;
  }
  if (start >= line.size()) {
    return std::nullopt;
  }
  if (line[start] == '<') {
    const std::size_t end = line.find('>', start + 1);
    if (end == std::string_view::npos) {
      return std::nullopt;
    }
    return MarkdownSourceLink{at, end + 1, std::string(line.substr(start + 1, end - start - 1))};
  }
  std::size_t end = start;
  while (end < line.size() && line[end] != ' ' && line[end] != '\t') {
    ++end;
  }
  return MarkdownSourceLink{at, end, std::string(line.substr(start, end - start))};
}

}

MarkdownLinkTarget ClassifyMarkdownLink(std::string_view destination) {
  MarkdownLinkTarget target;
  if (destination.empty()) {
    return target;
  }
  for (const std::string_view prefix : kWebPrefixes) {
    if (StartsWithFolded(destination, prefix)) {
      return MarkdownLinkTarget{.kind = MarkdownLinkKind::Web, .text = std::string(destination)};
    }
  }
  if (destination.front() == '#') {
    return MarkdownLinkTarget{.kind = MarkdownLinkKind::Heading,
                              .text = util::Utf8CaseFold(util::PercentDecode(destination.substr(1)))};
  }
  std::string_view path = destination;
  if (const std::size_t hash = path.find('#'); hash != std::string_view::npos) {
    const std::string_view fragment = path.substr(hash + 1);
    if (fragment.size() > 1 && fragment.front() == 'L') {
      target.line = PositiveNumber(fragment.substr(1)).value_or(0);
    }
    path = path.substr(0, hash);
  }
  path = path.substr(0, path.find('?'));
  if (target.line == 0) {
    TakeLineSuffix(path, target);
  }
  if (path.empty() || HasUriScheme(path)) {
    return MarkdownLinkTarget{};
  }
  target.kind = MarkdownLinkKind::File;
  target.text = util::PercentDecode(path);
  return target;
}

MarkdownFileLink ResolveMarkdownFileLink(std::string_view relative, const std::filesystem::path& document,
                                         const MarkdownScope& scope) {
  const std::filesystem::path name{std::string(relative)};
  std::optional<std::filesystem::path> path = ResolveInTree(name, document.parent_path(), scope.tree);
  if (!path.has_value()) {
    return MarkdownFileLink{.kind = MarkdownFileLinkKind::Outside};
  }
  std::filesystem::path tree = scope.tree;
  if (scope.local && !Exists(*path) && !scope.project_root.empty()) {
    if (std::optional<std::filesystem::path> in_project = ResolveInTree(name, scope.project_root, scope.project_root);
        in_project.has_value() && Exists(*in_project)) {
      path = std::move(in_project);
      tree = scope.project_root;
    }
  }
  if (!scope.local) {
    return MarkdownFileLink{.kind = MarkdownFileLinkKind::Text, .path = std::move(*path)};
  }
  if (!Exists(*path)) {
    return MarkdownFileLink{.kind = MarkdownFileLinkKind::NotFound, .path = std::move(*path)};
  }
  if (!StaysInTreeOnDisk(*path, tree)) {
    return MarkdownFileLink{.kind = MarkdownFileLinkKind::Outside};
  }
  if (IsTextFile(*path)) {
    return MarkdownFileLink{.kind = MarkdownFileLinkKind::Text, .path = std::move(*path)};
  }
  const MarkdownFileLinkKind kind = StartsAProgram(*path) ? MarkdownFileLinkKind::Program : MarkdownFileLinkKind::Other;
  return MarkdownFileLink{.kind = kind, .path = std::move(*path)};
}

std::optional<MarkdownSourceLink> MarkdownLinkAt(std::string_view line, std::size_t column) {
  if (column >= line.size()) {
    return std::nullopt;
  }
  const std::vector<Span> code = CodeSpans(line);
  if (InCode(code, column)) {
    return std::nullopt;
  }
  if (std::optional<MarkdownSourceLink> link = InlineLinkAt(line, column, code)) {
    return link;
  }
  if (std::optional<MarkdownSourceLink> link = AutolinkAt(line, column, code)) {
    return link;
  }
  if (std::optional<MarkdownSourceLink> link = BareUrlAt(line, column, code)) {
    return link;
  }
  std::optional<MarkdownSourceLink> definition = ReferenceDefinitionAt(line);
  if (definition.has_value() && column >= definition->begin && column < definition->end) {
    return definition;
  }
  return std::nullopt;
}

std::optional<std::uint32_t> FindMarkdownHeading(const MarkdownDocument& doc, std::string_view slug) {
  std::vector<std::pair<std::string, int>> seen;
  for (std::uint32_t b = 0; b < doc.blocks.size(); ++b) {
    if (doc.blocks[b].kind != MarkdownBlockKind::Heading) {
      continue;
    }
    std::string own = MarkdownHeadingSlug(doc.BlockText(doc.blocks[b]));
    const auto earlier = std::find_if(seen.begin(), seen.end(), [&](const auto& entry) { return entry.first == own; });
    std::string unique = own;
    if (earlier != seen.end()) {
      unique += "-" + std::to_string(++earlier->second);
    } else {
      seen.emplace_back(own, 0);
    }
    if (unique == slug) {
      return b;
    }
  }
  return std::nullopt;
}

std::string MarkdownLinkRefusal(MarkdownFileLinkKind kind, MarkdownTreeKind tree, std::string_view destination) {
  if (kind == MarkdownFileLinkKind::Outside) {
    return "The link points outside " + std::string(TreeName(tree)) + ": " + std::string(destination);
  }
  if (kind == MarkdownFileLinkKind::Program) {
    return "A link does not start programs: " + std::string(destination);
  }
  return "File not found: " + std::string(destination);
}

}
