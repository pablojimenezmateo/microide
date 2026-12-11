#pragma once

#include <array>
#include <cstddef>
#include <filesystem>
#include <span>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microide::tests::architecture {

std::filesystem::path RepoRoot();
std::string ReadText(const std::filesystem::path& path);
std::size_t LineNumberAt(std::string_view text, std::size_t offset);
std::vector<bool> BuildCodeMask(std::string_view text);
std::size_t CountCodeLines(std::string_view text);
std::size_t CountCodeLinesInFile(const std::filesystem::path& path);
bool MatchesCodeAt(std::string_view text,
                   const std::vector<bool>& is_code,
                   std::size_t pos,
                   std::string_view needle);
std::vector<std::size_t> FindCodeLiteralOccurrences(std::string_view text,
                                                    std::string_view literal);
std::vector<std::size_t> FindTryCatchStoViolations(std::string_view text);
inline constexpr std::array<std::string_view, 1> kDefaultSourceExtensions = {".cpp"};
std::vector<std::filesystem::path> SourceFilesUnder(
    const std::filesystem::path& root,
    std::span<const std::string_view> extensions = kDefaultSourceExtensions);
template <typename Visit>
void ForEachStringLiteral(const std::string& text, Visit&& visit) {
  enum class Lex { Code, LineComment, BlockComment, String, Char };
  Lex state = Lex::Code;
  std::size_t literal_start = 0;
  std::string literal;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    const char n = (i + 1 < text.size()) ? text[i + 1] : '\0';
    switch (state) {
      case Lex::Code:
        if (c == '/' && n == '/') { state = Lex::LineComment; ++i; }
        else if (c == '/' && n == '*') { state = Lex::BlockComment; ++i; }
        else if (c == '"') { state = Lex::String; literal_start = i; literal.clear(); }
        else if (c == '\'') { state = Lex::Char; }
        break;
      case Lex::LineComment:
        if (c == '\n') { state = Lex::Code; }
        break;
      case Lex::BlockComment:
        if (c == '*' && n == '/') { state = Lex::Code; ++i; }
        break;
      case Lex::String:
        if (c == '\\' && i + 1 < text.size()) { literal.push_back(c); literal.push_back(n); ++i; }
        else if (c == '"') { state = Lex::Code; visit(std::string_view(literal), literal_start); }
        else if (c == '\n') { state = Lex::Code; }
        else { literal.push_back(c); }
        break;
      case Lex::Char:
        if (c == '\\' && i + 1 < text.size()) { ++i; }
        else if (c == '\'' || c == '\n') { state = Lex::Code; }
        break;
    }
  }
}

std::vector<bool> BuildTestingGuardMask(const std::string& text);
std::optional<std::string> ExtractBraceDelimitedBody(const std::string& text,
                                                     std::size_t open_brace_index);
std::optional<std::pair<std::string, std::size_t>> ExtractMemberFunctionBodyWithOffset(
    const std::string& text, std::string_view signature_needle);

}
