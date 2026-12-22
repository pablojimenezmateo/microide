#include "architecture/ArchitectureRuleHelpers.h"
#include "architecture/SourcePattern.h"

#include <fstream>
#include <iostream>
#include <sstream>

namespace microide::tests::architecture {

void AppendViolations(RuleResult& result,
                      const std::filesystem::path& path,
                      const std::string& text,
                      const SourcePattern& pattern,
                      std::string_view message) {
  for (SourceMatchIterator it(text.begin(), text.end(), pattern), end; it != end; ++it) {
    result.violations.push_back(Violation{
        .path = path,
        .line = LineNumberAt(text, static_cast<std::size_t>(it->position())),
        .message = std::string(message),
    });
  }
}

void AppendCodeMaskRegexViolations(RuleResult& result,
                                   const std::filesystem::path& path,
                                   const std::string& text,
                                   const SourcePattern& pattern,
                                   std::string_view message) {
  std::vector<bool> is_code;
  for (SourceMatchIterator it(text.begin(), text.end(), pattern), end; it != end; ++it) {
    if (is_code.empty()) {
      is_code = BuildCodeMask(text);
    }
    const std::size_t start = static_cast<std::size_t>(it->position());
    const std::size_t len = static_cast<std::size_t>(it->length());
    bool in_code = true;
    for (std::size_t i = 0; i < len; ++i) {
      if (start + i >= is_code.size() || !is_code[start + i]) {
        in_code = false;
        break;
      }
    }
    if (!in_code) {
      continue;
    }
    result.violations.push_back(Violation{
        .path = path,
        .line = LineNumberAt(text, start),
        .message = std::string(message),
    });
  }
}

std::size_t CodeMaskedMatchCount(const std::string& text, const SourcePattern& pattern, std::vector<Violation>* where,
                                 const std::filesystem::path& path) {
  std::vector<bool> is_code;
  std::size_t count = 0;
  for (SourceMatchIterator it(text.begin(), text.end(), pattern), end; it != end; ++it) {
    if (is_code.empty()) {
      is_code = BuildCodeMask(text);
    }
    const auto start = static_cast<std::size_t>(it->position());
    if (start >= is_code.size() || !is_code[start]) {
      continue;
    }
    ++count;
    if (where != nullptr) {
      where->push_back(Violation{.path = path, .line = LineNumberAt(text, start), .message = {}});
    }
  }
  return count;
}

bool CodeMaskedPatternAppears(const std::string& text, const SourcePattern& pattern) {
  std::vector<bool> is_code;
  for (SourceMatchIterator it(text.begin(), text.end(), pattern), end; it != end; ++it) {
    if (is_code.empty()) {
      is_code = BuildCodeMask(text);
    }
    const std::size_t start = static_cast<std::size_t>(it->position());
    const std::size_t len = static_cast<std::size_t>(it->length());
    bool in_code = true;
    for (std::size_t i = 0; i < len; ++i) {
      if (start + i >= is_code.size() || !is_code[start + i]) {
        in_code = false;
        break;
      }
    }
    if (in_code) {
      return true;
    }
  }
  return false;
}

void AppendTrailingCodeRegexViolations(RuleResult& result,
                                       const std::filesystem::path& path,
                                       const std::string& text,
                                       const SourcePattern& pattern,
                                       std::string_view message) {
  std::vector<bool> is_code;
  for (SourceMatchIterator it(text.begin(), text.end(), pattern), end; it != end; ++it) {
    if (is_code.empty()) {
      is_code = BuildCodeMask(text);
    }
    const std::size_t start = static_cast<std::size_t>(it->position());
    const std::size_t len = static_cast<std::size_t>(it->length());
    if (len == 0) {
      continue;
    }
    const std::size_t last = start + len - 1;
    if (last >= is_code.size() || !is_code[last]) {
      continue;
    }
    result.violations.push_back(Violation{
        .path = path,
        .line = LineNumberAt(text, start),
        .message = std::string(message),
    });
  }
}

RuleResult CheckShellFileSize(const std::filesystem::path& repo_root,
                              std::string_view relative_path,
                              std::size_t limit) {
  RuleResult result;
  result.label = std::string(relative_path) + " size";
  result.hard_fail = true;
  const std::filesystem::path path = repo_root / relative_path;
  if (!RequireRuleTarget(result, path)) {
    return result;
  }
  const std::size_t lines = CountCodeLinesInFile(path);
  if (lines > limit) {
    result.violations.push_back(Violation{
        .path = path,
        .line = 1,
        .message = std::string(relative_path) + " has " + std::to_string(lines) +
                   " code lines; it should stay at or below " + std::to_string(limit) +
                   " (comments and blank lines excluded)",
    });
  }
  return result;
}

void RequireCountAtCap(RuleResult& result, const std::filesystem::path& scanned, std::vector<Violation> sites,
                       const RatchetCount& ratchet) {
  const std::string count = std::to_string(sites.size()) + " " + std::string(ratchet.noun);
  const std::string cap = std::to_string(ratchet.cap);
  if (sites.size() < ratchet.cap) {
    result.violations.push_back(Violation{
        .path = scanned,
        .line = 1,
        .message = count + " are below the cap of " + cap + ": lower the cap to " + std::to_string(sites.size()) +
                   ", or that many new ones pass unseen",
    });
    return;
  }
  if (sites.size() == ratchet.cap) {
    return;
  }
  for (Violation& site : sites) {
    site.message = count + " exceed the cap of " + cap + ": " + std::string(ratchet.advice);
    result.violations.push_back(std::move(site));
  }
}

bool RequireRuleTarget(RuleResult& result, const std::filesystem::path& path) {
  if (std::filesystem::exists(path)) {
    return true;
  }
  result.missing_targets.push_back(Violation{
      .path = path,
      .line = 1,
      .message = "architecture rule target is missing, so the rule scans nothing here -- point "
                 "the rule at the file's new location or delete the rule",
  });
  return false;
}

std::string ReadRuleTarget(RuleResult& result, const std::filesystem::path& path) {
  if (!RequireRuleTarget(result, path)) {
    return {};
  }
  return ReadText(path);
}

void ReportRule(const RuleResult& result) {
  if (result.violations.empty() && result.missing_targets.empty()) {
    return;
  }
  std::cerr << "ArchitectureInvariants warning: " << result.label << '\n';
  const std::filesystem::path repo_root = RepoRoot().lexically_normal();
  for (const Violation& violation : result.missing_targets) {
    std::cerr << "  " << violation.path.lexically_normal().generic_string() << ": "
              << violation.message << '\n';
  }
  for (const Violation& violation : result.violations) {
    const std::filesystem::path relative =
        violation.path.lexically_normal().lexically_relative(repo_root);
    const std::filesystem::path display_path =
        relative.empty() ? violation.path.lexically_normal() : relative;
    std::cerr << "  " << display_path.generic_string() << ':' << violation.line << ": "
              << violation.message << '\n';
  }
}

}
