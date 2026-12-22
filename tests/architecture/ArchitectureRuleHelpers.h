#pragma once

#include "architecture/ArchitectureFileScanner.h"
#include "architecture/SourcePattern.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace microide::tests::architecture {

struct Violation {
  std::filesystem::path path;
  std::size_t line = 0;
  std::string message;
};

struct RuleResult {
  std::string label;
  bool hard_fail = false;
  std::vector<Violation> violations;
  std::vector<Violation> missing_targets;
};

using ArchitectureRuleFn = RuleResult (*)(const std::filesystem::path&);
struct NamedRule {
  std::string_view name;
  ArchitectureRuleFn fn;
};

void ReportRule(const RuleResult& result);
void AppendViolations(RuleResult& result,
                      const std::filesystem::path& path,
                      const std::string& text,
                      const SourcePattern& pattern,
                      std::string_view message);
void AppendCodeMaskRegexViolations(RuleResult& result,
                                   const std::filesystem::path& path,
                                   const std::string& text,
                                   const SourcePattern& pattern,
                                   std::string_view message);
void AppendTrailingCodeRegexViolations(RuleResult& result,
                                       const std::filesystem::path& path,
                                       const std::string& text,
                                       const SourcePattern& pattern,
                                       std::string_view message);
bool CodeMaskedPatternAppears(const std::string& text, const SourcePattern& pattern);
std::size_t CodeMaskedMatchCount(const std::string& text, const SourcePattern& pattern, std::vector<Violation>* where,
                                 const std::filesystem::path& path);

RuleResult CheckShellFileSize(const std::filesystem::path& repo_root,
                              std::string_view relative_path,
                              std::size_t limit);

bool RequireRuleTarget(RuleResult& result, const std::filesystem::path& path);

struct RatchetCount {
  std::size_t cap;
  std::string_view noun;
  std::string_view advice;
};

void RequireCountAtCap(RuleResult& result, const std::filesystem::path& scanned, std::vector<Violation> sites,
                       const RatchetCount& ratchet);

inline bool IsWorkspaceRenderUnitName(std::string_view filename) {
  return filename.starts_with("WorkspaceShellRender") || filename.ends_with("Paint.cpp");
}

std::string ReadRuleTarget(RuleResult& result, const std::filesystem::path& path);

}
