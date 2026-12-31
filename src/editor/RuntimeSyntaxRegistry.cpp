#include "editor/RuntimeSyntaxRegistry.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "editor/HighlightPrefetch.h"
#include "editor/LineRegexSearch.h"
#include "editor/RuntimeSyntaxData.h"
#include "util/PerformanceCounters.h"
#include "util/PerformanceTrace.h"
#include "util/RegexUtil.h"
#include "util/StringUtil.h"
#include "util/ThreadName.h"

namespace microide::editor::runtime_syntax {

namespace {

constexpr std::size_t kSignatureDetectLineLimit = kFiletypeDetectHeadLines;
#ifdef PCRE2_MATCH_INVALID_UTF
constexpr uint32_t kRegexCompileOptions = PCRE2_UTF | PCRE2_UCP | PCRE2_MATCH_INVALID_UTF;
#else
constexpr uint32_t kRegexCompileOptions = PCRE2_UTF | PCRE2_UCP;
#endif

constexpr uint32_t kAsciiRegexCompileOptions = 0;

constexpr std::size_t kSignatureDetectLineBytes = 4096;

using MatchRange = util::RegexMatchRange;

struct RegionStartMatch {
  std::uint32_t region_id = 0;
  MatchRange match;
};

using CompiledRegex = util::CompiledRegex;
void FindAllRegex(std::string_view text,
                  const CompiledRegex& pattern,
                  std::size_t match_slot,
                  std::vector<MatchRange>& matches,
                  bool at_line_start = true);

enum : std::size_t {
  kSlotsPerRule = 8,
  kRuleSlotPattern = 0,
  kRuleSlotStart = 1,
  kRuleSlotEnd = 2,
  kRuleSlotSkip = 3,
  kRuleSlotAscii = 4,
  kSlotsPerDefinition = 3,
  kDefinitionSlotFilename = 0,
  kDefinitionSlotHeader = 1,
  kDefinitionSlotSignature = 2,
};

constexpr std::size_t kNoMatchSlot = static_cast<std::size_t>(-1);

constexpr std::size_t kLongestLineSearchedAfresh = 512;

std::size_t RuleMatchSlot(std::size_t rule_index, std::size_t kind) {
  return rule_index * kSlotsPerRule + kind;
}

util::RegexMatchData& ReusableMatchData(const CompiledRegex& pattern, std::size_t slot) {
  thread_local std::deque<util::RegexMatchData> match_data_slots;
  thread_local std::size_t cached_revision = 0;
  thread_local util::RegexMatchData unslotted;
  const std::size_t revision = RegistryRevision();
  if (revision != cached_revision) {
    match_data_slots.clear();
    unslotted = util::RegexMatchData();
    cached_revision = revision;
  }
  if (slot == kNoMatchSlot) {
    unslotted = pattern.CreateMatchData();
    return unslotted;
  }
  if (slot >= match_data_slots.size()) {
    match_data_slots.resize(slot + 1);
  }
  util::RegexMatchData& data = match_data_slots[slot];
  if (!data.valid()) {
    data = pattern.CreateMatchData();
  }
  return data;
}

class CharacterClassTracker {
 public:
  bool inside() const { return inside_; }

  void Escaped() { at_class_start_ = false; }

  void Plain(std::string_view pattern, std::size_t at) {
    const char c = pattern[at];
    if (!inside_) {
      inside_ = c == '[';
      at_class_start_ = inside_;
      return;
    }
    if (in_named_set_) {
      in_named_set_ = !(c == ']' && pattern[at - 1] == ':');
      return;
    }
    if (c == '^' && at_class_start_ && pattern[at - 1] == '[') {
      return;
    }
    if (c == ']' && !at_class_start_) {
      inside_ = false;
      return;
    }
    in_named_set_ = c == '[' && at + 1 < pattern.size() && pattern[at + 1] == ':';
    at_class_start_ = false;
  }

 private:
  bool inside_ = false;
  bool at_class_start_ = false;
  bool in_named_set_ = false;
};

std::string NormalizePattern(std::string_view pattern) {
  std::string normalized;
  normalized.reserve(pattern.size());
  CharacterClassTracker character_class;
  for (std::size_t i = 0; i < pattern.size(); ++i) {
    if (pattern[i] == '\\' && i + 1 < pattern.size()) {
      const char escaped = pattern[++i];
      const bool word_edge = (escaped == '<' || escaped == '>') && !character_class.inside();
      normalized.push_back('\\');
      normalized.push_back(word_edge ? 'b' : escaped);
      character_class.Escaped();
      continue;
    }
    character_class.Plain(pattern, i);
    normalized.push_back(pattern[i]);
  }
  return normalized;
}

CompiledRegex CompileSyntaxRegex(std::string_view pattern) {
  return CompiledRegex(NormalizePattern(pattern), kRegexCompileOptions);
}

CompiledRegex CompileSyntaxRegex(std::string_view pattern, std::string error_prefix) {
  return CompiledRegex(NormalizePattern(pattern), kRegexCompileOptions, std::move(error_prefix));
}

CompiledRegex CompileAsciiSyntaxRegex(std::string_view pattern) {
  return CompiledRegex(NormalizePattern(pattern), kAsciiRegexCompileOptions);
}

struct RuleRegexChoice {
  const CompiledRegex* regex = nullptr;
  std::size_t slot = 0;
};

RuleRegexChoice ChooseRuleRegex(const CompiledRegex& unicode,
                                const CompiledRegex& ascii,
                                std::size_t rule_index,
                                std::size_t kind,
                                bool ascii_subject) {
  if (ascii_subject && ascii.valid()) {
    return {&ascii, RuleMatchSlot(rule_index, kind + kRuleSlotAscii)};
  }
  return {&unicode, RuleMatchSlot(rule_index, kind)};
}

struct RuleSearch {
  RuleRegexChoice pattern;
  RuleRegexChoice skip;
  bool allow_zero_length = false;
};

std::optional<MatchRange> FindFirstRegex(std::string_view text,
                                         const CompiledRegex& pattern,
                                         std::size_t match_slot,
                                         const CompiledRegex* skip = nullptr,
                                         std::size_t skip_slot = kNoMatchSlot,
                                         bool allow_zero_length = false,
                                         bool at_line_start = true) {
  if (!pattern.valid()) {
    return std::nullopt;
  }
  if (skip != nullptr && skip->valid()) {
    thread_local std::vector<MatchRange> skip_matches;
    FindAllRegex(text, *skip, skip_slot, skip_matches, at_line_start);
    if (skip_matches.empty()) {
      return FindFirstRegex(text, pattern, match_slot, nullptr, kNoMatchSlot, allow_zero_length,
                            at_line_start);
    }
    thread_local std::string masked_buf;
    masked_buf.assign(text);
    for (const MatchRange match : skip_matches) {
      std::fill(masked_buf.begin() + static_cast<std::ptrdiff_t>(match.start),
                masked_buf.begin() + static_cast<std::ptrdiff_t>(match.end), '\0');
    }
    return FindFirstRegex(masked_buf, pattern, match_slot, nullptr, kNoMatchSlot, allow_zero_length,
                          at_line_start);
  }

  auto& match_data = ReusableMatchData(pattern, match_slot);
  if (!match_data.valid()) {
    return std::nullopt;
  }

  const std::uint32_t match_options = at_line_start ? 0u : PCRE2_NOTBOL;
  const int rc = pattern.Match(text, 0, match_data, match_options);
  if (rc < 0) {
    return std::nullopt;
  }

  util::RegexMatchRange range;
  if (!pattern.CaptureRange(match_data, text.size(), &range) ||
      range.start > range.end || (!allow_zero_length && range.start >= range.end)) {
    return std::nullopt;
  }
  return MatchRange{range.start, range.end};
}

void FindAllRegex(std::string_view text,
                  const CompiledRegex& pattern,
                  std::size_t match_slot,
                  std::vector<MatchRange>& matches,
                  bool at_line_start) {
  matches.clear();
  if (!pattern.valid() || text.empty()) {
    return;
  }
  auto& match_data = ReusableMatchData(pattern, match_slot);
  if (match_data.valid()) {
    AppendNonEmptyMatches(text, {.regex = &pattern, .slot = match_slot, .match_data = &match_data}, at_line_start,
                          matches);
  }
}

std::optional<MatchRange> FindFirstInTail(std::string_view line, std::size_t cursor, const RuleSearch& search,
                                          LineRegexSearch* remembered) {
  const bool skips = search.skip.regex->valid();
  if (remembered == nullptr) {
    return FindFirstRegex(line.substr(cursor), *search.pattern.regex, search.pattern.slot,
                          skips ? search.skip.regex : nullptr, search.skip.slot, search.allow_zero_length, cursor == 0);
  }
  if (!search.pattern.regex->valid()) {
    return std::nullopt;
  }
  const auto slotted = [](const RuleRegexChoice& choice) {
    return SlottedRegex{
        .regex = choice.regex, .slot = choice.slot, .match_data = &ReusableMatchData(*choice.regex, choice.slot)};
  };
  const SlottedRegex pattern = slotted(search.pattern);
  const std::optional<SlottedRegex> skip = skips ? std::optional(slotted(search.skip)) : std::nullopt;
  std::optional<MatchRange> match = remembered->FirstInTail(cursor, pattern, skip.has_value() ? &*skip : nullptr);
  if (!match.has_value() || match->start > match->end || (!search.allow_zero_length && match->start == match->end)) {
    return std::nullopt;
  }
  match->start -= cursor;
  match->end -= cursor;
  return match;
}

bool RegexMatches(std::string_view text,
                  const CompiledRegex& pattern,
                  std::size_t match_slot = kNoMatchSlot) {
  return FindFirstRegex(text, pattern, match_slot).has_value();
}

struct Rule {
  GeneratedRuleKind kind = GeneratedRuleKind::Pattern;
  SyntaxTokenKind group = SyntaxTokenKind::Plain;
  SyntaxTokenKind limit_group = SyntaxTokenKind::Plain;
  mutable CompiledRegex pattern;
  mutable CompiledRegex start;
  mutable CompiledRegex end;
  mutable CompiledRegex skip;
  mutable CompiledRegex pattern_ascii;
  mutable CompiledRegex start_ascii;
  mutable CompiledRegex end_ascii;
  mutable CompiledRegex skip_ascii;
  const char* pattern_src = nullptr;
  const char* start_src = nullptr;
  const char* end_src = nullptr;
  const char* skip_src = nullptr;
  std::size_t first_child = 0;
  std::size_t child_count = 0;
  std::uint32_t parent_region_id = 0;
};

struct Definition {
  std::string filetype;
  CompiledRegex filename_regex;
  CompiledRegex header_regex;
  CompiledRegex signature_regex;
  std::size_t first_rule = 0;
  std::size_t rule_count = 0;
  bool lazy_rules = false;
  std::unordered_map<std::uint32_t, std::vector<std::size_t>> pattern_rule_indices_by_parent;
  std::unordered_map<std::uint32_t, std::vector<std::size_t>> region_rule_indices_by_parent;
};

struct Registry {
  std::vector<Definition> definitions;
  std::vector<Rule> rules;
  std::uint32_t default_definition_id = 0;
  std::size_t plugin_definition_count = 0;
  mutable std::vector<std::once_flag> definition_compile_flags;
};

std::size_t DefinitionMatchSlot(const Registry& registry,
                                std::size_t definition_index,
                                std::size_t kind) {
  return registry.rules.size() * kSlotsPerRule + definition_index * kSlotsPerDefinition + kind;
}

struct BuildOutput {
  Registry registry;
  std::size_t loaded_runtime_definition_count = 0;
};

bool Contains(std::string_view text, std::string_view needle) {
  return text.find(needle) != std::string_view::npos;
}

SyntaxTokenKind TokenKindForGroupName(std::string_view group_name) {
  if (group_name.empty() || group_name == "default" || group_name == "identifier" ||
      group_name.starts_with("identifier.var") || group_name.starts_with("identifier.builtin")) {
    return SyntaxTokenKind::Plain;
  }

  if (group_name == "todo" || group_name.starts_with("todo") || group_name == "error" ||
      group_name.starts_with("error") || group_name == "underlined" ||
      group_name.starts_with("underlined")) {
    return SyntaxTokenKind::Constant;
  }

  if (group_name.starts_with("comment")) {
    return SyntaxTokenKind::Comment;
  }
  if (group_name == "string" || group_name.starts_with("string") ||
      Contains(group_name, ".string")) {
    return SyntaxTokenKind::String;
  }
  if (Contains(group_name, "number")) {
    return SyntaxTokenKind::Number;
  }
  if (group_name == "preproc" || group_name.starts_with("preproc") ||
      Contains(group_name, "macro")) {
    return SyntaxTokenKind::Preprocessor;
  }
  if (group_name == "symbol.tag" || group_name.starts_with("symbol.tag") ||
      group_name == "statement" || group_name.starts_with("statement") ||
      group_name == "special" || group_name.starts_with("special") ||
      Contains(group_name, "keyword")) {
    return SyntaxTokenKind::Keyword;
  }
  if (group_name == "symbol.operator" || group_name.starts_with("symbol.operator") ||
      group_name == "symbol.brackets" || group_name.starts_with("symbol.brackets") ||
      Contains(group_name, "operator")) {
    return SyntaxTokenKind::Operator;
  }
  if (group_name == "type" || group_name.starts_with("type") ||
      Contains(group_name, ".class") || Contains(group_name, ".struct")) {
    return SyntaxTokenKind::Type;
  }
  if (group_name == "constant" || group_name.starts_with("constant")) {
    return SyntaxTokenKind::Constant;
  }

  return SyntaxTokenKind::Plain;
}

void RecordBuildError(std::vector<std::string>* errors, std::string error_message) {
  if (errors != nullptr && !error_message.empty()) {
    errors->push_back(std::move(error_message));
  }
}

std::string JoinSyntaxPatterns(const std::vector<std::string>& patterns) {
  if (patterns.empty()) {
    return {};
  }

  std::string result;
  std::size_t total = patterns.size() - 1;
  for (const auto& p : patterns) {
    total += p.size() + 4;
  }
  result.reserve(total);
  for (std::size_t i = 0; i < patterns.size(); ++i) {
    if (i != 0) {
      result += '|';
    }
    result += "(?:";
    result += patterns[i];
    result += ')';
  }
  return result;
}

bool ValidateCompiledRegex(const CompiledRegex& regex, std::vector<std::string>* errors) {
  if (regex.valid() || regex.error().empty()) {
    return regex.valid();
  }
  RecordBuildError(errors, regex.error());
  return false;
}

CompiledRegex CompileMergedSyntaxRegex(const std::vector<std::string>& patterns,
                                       std::string error_prefix,
                                       std::vector<std::string>* errors) {
  if (patterns.empty()) {
    return {};
  }

  CompiledRegex regex = CompileSyntaxRegex(JoinSyntaxPatterns(patterns), std::move(error_prefix));
  if (!ValidateCompiledRegex(regex, errors)) {
    return {};
  }
  return regex;
}

bool AppendRuntimeRule(Registry& registry,
                       const RuntimeSyntaxRuleData& runtime_rule,
                       std::uint32_t parent_region_id,
                       const std::filesystem::path& source_path,
                       std::vector<std::string>* errors) {
  const std::size_t rule_index = registry.rules.size();
  Rule rule;
  rule.kind = runtime_rule.kind;
  rule.group = TokenKindForGroupName(runtime_rule.group_name);
  rule.limit_group = TokenKindForGroupName(
      runtime_rule.limit_group_name.empty() ? runtime_rule.group_name : runtime_rule.limit_group_name);
  rule.parent_region_id = parent_region_id;

  const std::string source_text = source_path.string();
  if (runtime_rule.kind == GeneratedRuleKind::Pattern) {
    rule.pattern = CompileSyntaxRegex(runtime_rule.pattern,
                                      "invalid syntax pattern in " + source_text);
    if (!ValidateCompiledRegex(rule.pattern, errors)) {
      return false;
    }
    rule.pattern_ascii = CompileAsciiSyntaxRegex(runtime_rule.pattern);
  } else {
    rule.start = CompileSyntaxRegex(runtime_rule.start_regex,
                                    "invalid syntax region start in " + source_text);
    rule.end = CompileSyntaxRegex(runtime_rule.end_regex,
                                  "invalid syntax region end in " + source_text);
    if (!runtime_rule.skip_regex.empty()) {
      rule.skip = CompileSyntaxRegex(runtime_rule.skip_regex,
                                     "invalid syntax region skip in " + source_text);
    }
    if (!ValidateCompiledRegex(rule.start, errors) || !ValidateCompiledRegex(rule.end, errors) ||
        (!runtime_rule.skip_regex.empty() && !ValidateCompiledRegex(rule.skip, errors))) {
      return false;
    }
    rule.start_ascii = CompileAsciiSyntaxRegex(runtime_rule.start_regex);
    rule.end_ascii = CompileAsciiSyntaxRegex(runtime_rule.end_regex);
    if (!runtime_rule.skip_regex.empty()) {
      rule.skip_ascii = CompileAsciiSyntaxRegex(runtime_rule.skip_regex);
    }
  }

  registry.rules.push_back(std::move(rule));

  if (runtime_rule.kind == GeneratedRuleKind::Region) {
    if (!runtime_rule.children.empty()) {
      registry.rules[rule_index].first_child = registry.rules.size();
    }
    const std::uint32_t region_id = static_cast<std::uint32_t>(rule_index + 1);
    for (const auto& child : runtime_rule.children) {
      if (!AppendRuntimeRule(registry, child, region_id, source_path, errors)) {
        return false;
      }
      ++registry.rules[rule_index].child_count;
    }
  }

  return true;
}

bool AppendRuntimeDefinition(Registry& registry,
                             const RuntimeSyntaxDefinitionData& runtime_definition,
                             std::vector<std::string>* errors) {
  const std::size_t rules_before = registry.rules.size();
  const std::size_t definitions_before = registry.definitions.size();

  Definition definition;
  definition.filetype = runtime_definition.filetype;
  definition.filename_regex = CompileMergedSyntaxRegex(
      runtime_definition.filename_patterns,
      "invalid syntax filename matcher in " + runtime_definition.source_path.string(), errors);
  definition.header_regex = CompileMergedSyntaxRegex(
      runtime_definition.header_patterns,
      "invalid syntax header matcher in " + runtime_definition.source_path.string(), errors);
  definition.signature_regex = CompileMergedSyntaxRegex(
      runtime_definition.signature_patterns,
      "invalid syntax signature matcher in " + runtime_definition.source_path.string(), errors);
  if ((!runtime_definition.filename_patterns.empty() && !definition.filename_regex.valid()) ||
      (!runtime_definition.header_patterns.empty() && !definition.header_regex.valid()) ||
      (!runtime_definition.signature_patterns.empty() && !definition.signature_regex.valid())) {
    registry.rules.resize(rules_before);
    registry.definitions.resize(definitions_before);
    return false;
  }

  definition.first_rule = registry.rules.size();
  for (const auto& rule : runtime_definition.rules) {
    if (!AppendRuntimeRule(registry, rule, 0, runtime_definition.source_path, errors)) {
      registry.rules.resize(rules_before);
      registry.definitions.resize(definitions_before);
      return false;
    }
  }
  definition.rule_count = registry.rules.size() - definition.first_rule;
  registry.definitions.push_back(std::move(definition));
  return true;
}

void AppendGeneratedDefinitions(Registry& registry) {
  const std::size_t rule_offset = registry.rules.size();
  registry.rules.reserve(registry.rules.size() + kGeneratedRuleCount);
  for (std::size_t i = 0; i < kGeneratedRuleCount; ++i) {
    const GeneratedRuleData& generated = kGeneratedRules[i];
    Rule rule;
    rule.kind = generated.kind;
    rule.group = TokenKindForGroupName(generated.group_name == nullptr ? "" : generated.group_name);
    rule.limit_group =
        TokenKindForGroupName(generated.limit_group_name == nullptr ? "" : generated.limit_group_name);
    rule.pattern_src = generated.pattern;
    rule.start_src = generated.start_regex;
    rule.end_src = generated.end_regex;
    rule.skip_src = generated.skip_regex;
    rule.first_child =
        generated.child_count == 0 ? 0 : rule_offset + generated.first_child;
    rule.child_count = generated.child_count;
    rule.parent_region_id = generated.parent_region_id == 0
                                ? 0
                                : static_cast<std::uint32_t>(rule_offset + generated.parent_region_id);
    registry.rules.push_back(std::move(rule));
  }

  registry.definitions.reserve(registry.definitions.size() + kGeneratedDefinitionCount);
  for (std::size_t i = 0; i < kGeneratedDefinitionCount; ++i) {
    const GeneratedDefinitionData& generated = kGeneratedDefinitions[i];
    Definition definition;
    definition.filetype = generated.filetype == nullptr ? "" : generated.filetype;
    if (generated.filename_regex != nullptr) {
      definition.filename_regex = CompileSyntaxRegex(generated.filename_regex);
    }
    if (generated.header_regex != nullptr) {
      definition.header_regex = CompileSyntaxRegex(generated.header_regex);
    }
    if (generated.signature_regex != nullptr) {
      definition.signature_regex = CompileSyntaxRegex(generated.signature_regex);
    }
    definition.first_rule = rule_offset + generated.first_rule;
    definition.rule_count = generated.rule_count;
    definition.lazy_rules = true;
    registry.definitions.push_back(std::move(definition));
  }
}

void PartitionDefinitionRules(Registry& registry) {
  for (Definition& definition : registry.definitions) {
    definition.pattern_rule_indices_by_parent.clear();
    definition.region_rule_indices_by_parent.clear();
    const std::size_t end_rule = definition.first_rule + definition.rule_count;
    for (std::size_t index = definition.first_rule; index < end_rule; ++index) {
      const Rule& rule = registry.rules[index];
      auto& table = rule.kind == GeneratedRuleKind::Pattern
                        ? definition.pattern_rule_indices_by_parent
                        : definition.region_rule_indices_by_parent;
      table[rule.parent_region_id].push_back(index);
    }
  }
  registry.definition_compile_flags = std::vector<std::once_flag>(registry.definitions.size());
}

Registry BuildGeneratedRegistry() {
  Registry registry;
  AppendGeneratedDefinitions(registry);
  for (std::size_t i = 0; i < registry.definitions.size(); ++i) {
    if (registry.definitions[i].filetype == "unknown") {
      registry.default_definition_id = static_cast<std::uint32_t>(i + 1);
      break;
    }
  }
  if (registry.default_definition_id == 0 && !registry.definitions.empty()) {
    registry.default_definition_id = 1;
  }
  PartitionDefinitionRules(registry);
  return registry;
}

const Registry& BuiltInRegistry() {
  static const Registry registry = BuildGeneratedRegistry();
  return registry;
}

void AppendRegistryWithOffset(Registry& destination, const Registry& source) {
  const std::size_t rule_offset = destination.rules.size();
  const std::size_t definition_offset = destination.definitions.size();

  destination.rules.reserve(destination.rules.size() + source.rules.size());
  for (Rule rule : source.rules) {
    if (rule.first_child != 0) {
      rule.first_child += rule_offset;
    }
    if (rule.parent_region_id != 0) {
      rule.parent_region_id += static_cast<std::uint32_t>(rule_offset);
    }
    destination.rules.push_back(std::move(rule));
  }

  destination.definitions.reserve(destination.definitions.size() + source.definitions.size());
  for (Definition definition : source.definitions) {
    definition.first_rule += rule_offset;
    destination.definitions.push_back(std::move(definition));
  }

  if (destination.default_definition_id == 0 && source.default_definition_id != 0) {
    destination.default_definition_id =
        static_cast<std::uint32_t>(definition_offset + source.default_definition_id);
  }
}

BuildOutput BuildRegistry(const std::vector<RuntimeSyntaxDefinitionData>& runtime_definitions,
                          std::vector<std::string>* errors) {
  BuildOutput output;
  if (runtime_definitions.empty()) {
    return output;
  }

  for (const auto& definition : runtime_definitions) {
    if (AppendRuntimeDefinition(output.registry, definition, errors)) {
      ++output.loaded_runtime_definition_count;
    }
  }

  output.registry.plugin_definition_count = output.registry.definitions.size();
  AppendRegistryWithOffset(output.registry, BuiltInRegistry());

  for (std::size_t i = 0; i < output.registry.definitions.size(); ++i) {
    if (output.registry.definitions[i].filetype == "unknown") {
      output.registry.default_definition_id = static_cast<std::uint32_t>(i + 1);
      break;
    }
  }

  if (output.registry.default_definition_id == 0 && !output.registry.definitions.empty()) {
    output.registry.default_definition_id = 1;
  }

  PartitionDefinitionRules(output.registry);
  return output;
}

Registry& MutableRegistry() {
  static Registry registry;
  return registry;
}

std::atomic<std::size_t>& MutableRegistryRevision() {
  static std::atomic<std::size_t> revision{1};
  return revision;
}

const Registry& GetRegistry() {
  const Registry& mutable_registry = MutableRegistry();
  return mutable_registry.definitions.empty() ? BuiltInRegistry() : mutable_registry;
}

const Definition* DefinitionById(const Registry& registry, std::uint32_t definition_id) {
  if (definition_id == 0 || definition_id > registry.definitions.size()) {
    return nullptr;
  }
  return &registry.definitions[definition_id - 1];
}

void EnsureDefinitionCompiled(const Registry& registry, std::uint32_t definition_id) {
  if (definition_id == 0 || definition_id > registry.definitions.size()) {
    return;
  }
  const Definition& definition = registry.definitions[definition_id - 1];
  if (!definition.lazy_rules ||
      definition_id > registry.definition_compile_flags.size()) {
    return;
  }
  std::call_once(registry.definition_compile_flags[definition_id - 1], [&]() {
    util::PerformanceTrace::Scope compile_scope("RuntimeSyntaxRegistry::CompileDefinitionRules");
    const std::size_t end_rule = definition.first_rule + definition.rule_count;
    for (std::size_t index = definition.first_rule;
         index < end_rule && index < registry.rules.size(); ++index) {
      const Rule& rule = registry.rules[index];
      if (rule.pattern_src != nullptr) {
        rule.pattern = CompileSyntaxRegex(rule.pattern_src);
        rule.pattern_ascii = CompileAsciiSyntaxRegex(rule.pattern_src);
      }
      if (rule.start_src != nullptr) {
        rule.start = CompileSyntaxRegex(rule.start_src);
        rule.start_ascii = CompileAsciiSyntaxRegex(rule.start_src);
      }
      if (rule.end_src != nullptr) {
        rule.end = CompileSyntaxRegex(rule.end_src);
        rule.end_ascii = CompileAsciiSyntaxRegex(rule.end_src);
      }
      if (rule.skip_src != nullptr) {
        rule.skip = CompileSyntaxRegex(rule.skip_src);
        rule.skip_ascii = CompileAsciiSyntaxRegex(rule.skip_src);
      }
    }
  });
}

const Rule* RuleByRegionId(const Registry& registry, std::uint32_t region_id) {
  if (region_id == 0 || region_id > registry.rules.size()) {
    return nullptr;
  }
  const Rule& rule = registry.rules[region_id - 1];
  return rule.kind == GeneratedRuleKind::Region ? &rule : nullptr;
}

void MarkRange(std::vector<SyntaxTokenKind>& tokens,
               std::size_t start,
               std::size_t end,
               SyntaxTokenKind kind) {
  const std::size_t safe_end = std::min(end, tokens.size());
  for (std::size_t i = start; i < safe_end; ++i) {
    tokens[i] = kind;
  }
}

void ApplyPatternRules(const Registry& registry,
                       const Definition& definition,
                       std::uint32_t parent_region_id,
                       std::string_view segment,
                       std::size_t absolute_offset,
                       std::vector<SyntaxTokenKind>& tokens,
                       SyntaxTokenKind base_kind,
                       bool ascii_subject) {
  if (segment.empty()) {
    return;
  }

  if (base_kind != SyntaxTokenKind::Plain) {
    MarkRange(tokens, absolute_offset, absolute_offset + segment.size(), base_kind);
  }

  const auto rule_it = definition.pattern_rule_indices_by_parent.find(parent_region_id);
  if (rule_it == definition.pattern_rule_indices_by_parent.end()) {
    return;
  }
  thread_local std::vector<MatchRange> matches;
  for (const std::size_t index : rule_it->second) {
    const Rule& rule = registry.rules[index];
    if (!rule.pattern.valid()) {
      continue;
    }

    const RuleRegexChoice pattern =
        ChooseRuleRegex(rule.pattern, rule.pattern_ascii, index, kRuleSlotPattern, ascii_subject);
    FindAllRegex(segment, *pattern.regex, pattern.slot, matches,
                 absolute_offset == 0);
    for (const MatchRange match : matches) {
      MarkRange(tokens, absolute_offset + match.start, absolute_offset + match.end, rule.group);
    }
  }
}

std::optional<RegionStartMatch> FindEarliestRegionStart(const Registry& registry,
                                                        const Definition& definition,
                                                        std::uint32_t parent_region_id,
                                                        std::string_view line,
                                                        std::size_t cursor,
                                                        std::size_t search_limit,
                                                        bool ascii_subject,
                                                        LineRegexSearch* remembered) {
  std::optional<RegionStartMatch> best_match;
  const auto rule_it = definition.region_rule_indices_by_parent.find(parent_region_id);
  if (rule_it == definition.region_rule_indices_by_parent.end()) {
    return std::nullopt;
  }
  for (const std::size_t index : rule_it->second) {
    const Rule& rule = registry.rules[index];
    if (!rule.start.valid()) {
      continue;
    }

    const std::optional<MatchRange> match = FindFirstInTail(
        line, cursor,
        {.pattern = ChooseRuleRegex(rule.start, rule.start_ascii, index, kRuleSlotStart, ascii_subject),
         .skip = ChooseRuleRegex(rule.skip, rule.skip_ascii, index, kRuleSlotSkip, ascii_subject)},
        remembered);
    if (!match.has_value() || match->start >= search_limit) {
      continue;
    }

    if (!best_match.has_value() || match->start < best_match->match.start) {
      best_match = RegionStartMatch{
          .region_id = static_cast<std::uint32_t>(index + 1),
          .match = *match,
      };
    }
  }
  return best_match;
}

void HighlightLineScoped(const Registry& registry,
                         std::uint32_t definition_id,
                         const std::uint32_t* initial_stack,
                         std::uint8_t initial_depth,
                         std::string_view line,
                         std::vector<SyntaxTokenKind>& tokens,
                         SyntaxState* end_state,
                         bool want_tokens) {
  const Definition* definition = DefinitionById(registry, definition_id);
  EnsureDefinitionCompiled(registry, definition_id);

  const bool ascii_line = util::IsAllAscii(line);
  thread_local LineRegexSearch line_search;
  LineRegexSearch* const remembered = line.size() > kLongestLineSearchedAfresh ? &line_search : nullptr;
  if (remembered != nullptr) {
    remembered->Begin(line);
  }

  std::uint32_t stack[SyntaxState::kMaxRegionDepth] = {};
  std::size_t depth = std::min<std::size_t>(initial_depth, SyntaxState::kMaxRegionDepth);
  for (std::size_t i = 0; i < depth; ++i) {
    stack[i] = initial_stack[i];
  }

  const auto write_state = [&]() {
    if (end_state == nullptr) {
      return;
    }
    *end_state = SyntaxState{};
    end_state->definition_id = definition_id;
    end_state->region_depth = static_cast<std::uint8_t>(depth);
    for (std::size_t i = 0; i < depth; ++i) {
      end_state->region_stack[i] = stack[i];
    }
  };

  std::size_t cursor = 0;
  while (cursor <= line.size()) {
    const std::uint32_t region_id = depth == 0 ? 0u : stack[depth - 1];
    const Rule* region = region_id == 0 ? nullptr : RuleByRegionId(registry, region_id);
    if (region_id != 0 && region == nullptr) {
      --depth;
      continue;
    }
    if (region_id == 0 && cursor >= line.size()) {
      break;
    }

    const std::string_view tail = line.substr(cursor);
    std::optional<MatchRange> end_match;
    if (region != nullptr) {
      const std::size_t region_rule_index = region_id - 1;
      end_match = FindFirstInTail(
          line, cursor,
          {.pattern = ChooseRuleRegex(region->end, region->end_ascii, region_rule_index, kRuleSlotEnd, ascii_line),
           .skip = ChooseRuleRegex(region->skip, region->skip_ascii, region_rule_index, kRuleSlotSkip, ascii_line),
           .allow_zero_length = true},
          remembered);
    }
    const bool closes_immediately = end_match.has_value() && end_match->start == 0;
    const std::size_t search_limit =
        region != nullptr && end_match.has_value() ? end_match->start : tail.size();
    const std::optional<RegionStartMatch> next_region =
        (closes_immediately || definition == nullptr)
            ? std::optional<RegionStartMatch>{}
            : FindEarliestRegionStart(registry, *definition, region_id, line, cursor, search_limit, ascii_line,
                                      remembered);
    const std::size_t segment_end =
        next_region.has_value() ? next_region->match.start : search_limit;

    if (want_tokens) {
      const SyntaxTokenKind base_kind =
          region != nullptr ? region->group : SyntaxTokenKind::Plain;
      if (definition != nullptr) {
        ApplyPatternRules(registry, *definition, region_id, tail.substr(0, segment_end), cursor,
                          tokens, base_kind, ascii_line);
      } else if (region != nullptr && region->group != SyntaxTokenKind::Plain) {
        MarkRange(tokens, cursor, cursor + segment_end, region->group);
      }
    }

    if (next_region.has_value()) {
      const Rule* nested_region = RuleByRegionId(registry, next_region->region_id);
      if (nested_region == nullptr) {
        break;
      }
      MarkRange(tokens, cursor + next_region->match.start, cursor + next_region->match.end,
                nested_region->limit_group);
      const std::size_t advanced = cursor + next_region->match.end;
      if (depth < SyntaxState::kMaxRegionDepth) {
        stack[depth++] = next_region->region_id;
      } else if (advanced == cursor) {
        break;
      }
      cursor = advanced;
      continue;
    }

    if (region != nullptr && end_match.has_value()) {
      MarkRange(tokens, cursor + end_match->start, cursor + end_match->end, region->limit_group);
      cursor += end_match->end;
      --depth;
      continue;
    }

    write_state();
    return;
  }

  write_state();
}

struct LikelyFiletypes {
  std::string_view name;
  std::array<std::string_view, 4> filetypes{};
};

constexpr LikelyFiletypes kFiletypesByFilename[] = {
    {"cmakelists.txt", {"cmake"}},   {"containerfile", {"dockerfile"}}, {"dockerfile", {"dockerfile"}},
    {"go.mod", {"gomod"}},           {"makefile", {"makefile"}},        {"meson.build", {"meson"}},
    {"meson.options", {"meson"}},    {"meson_options.txt", {"meson"}},
};

constexpr LikelyFiletypes kFiletypesByExtension[] = {
    {".bash", {"shell"}},
    {".c", {"c"}},
    {".cc", {"c++"}},
    {".cjs", {"javascript"}},
    {".cpp", {"c++"}},
    {".cs", {"csharp"}},
    {".cxx", {"c++"}},
    {".def", {"c", "c++", "hc", "objective-c"}},
    {".go", {"go"}},
    {".h", {"c", "c++", "hc", "objective-c"}},
    {".hc", {"hc"}},
    {".hh", {"c++", "hc"}},
    {".hpp", {"c++"}},
    {".hxx", {"c++"}},
    {".ii", {"c", "c++", "hc", "objective-c"}},
    {".java", {"java"}},
    {".js", {"javascript"}},
    {".json", {"json"}},
    {".kt", {"kotlin"}},
    {".kts", {"kotlin"}},
    {".lua", {"lua"}},
    {".m", {"objective-c", "octave"}},
    {".markdown", {"markdown"}},
    {".md", {"markdown"}},
    {".mjs", {"javascript"}},
    {".mkd", {"markdown"}},
    {".mkdn", {"markdown"}},
    {".mm", {"objective-c"}},
    {".py", {"python"}},
    {".py2", {"python2"}},
    {".py3", {"python"}},
    {".pyw", {"python"}},
    {".rake", {"ruby"}},
    {".rb", {"ruby"}},
    {".rs", {"rust"}},
    {".sh", {"shell"}},
    {".swift", {"swift"}},
    {".toml", {"toml"}},
    {".ts", {"typescript"}},
    {".tsx", {"typescript"}},
    {".yaml", {"yaml"}},
    {".yml", {"yaml"}},
};

std::span<const std::string_view> FiletypesNamed(std::span<const LikelyFiletypes> table, std::string_view name) {
  const auto row = std::ranges::find(table, name, &LikelyFiletypes::name);
  if (row == table.end()) {
    return {};
  }
  const auto end = std::ranges::find(row->filetypes, std::string_view());
  return {row->filetypes.begin(), end};
}

std::span<const std::string_view> LikelyFiletypesOf(const std::filesystem::path& path) {
  const auto by_name = FiletypesNamed(kFiletypesByFilename, util::ToLowerAscii(path.filename().string()));
  return !by_name.empty() ? by_name
                          : FiletypesNamed(kFiletypesByExtension, util::ToLowerAscii(path.extension().string()));
}

class DefinitionDetector {
 public:
  DefinitionDetector(const Registry& registry, const std::filesystem::path& path, const LineSpan* lines,
                     bool* content_consulted)
      : registry_(registry), path_(path), path_text_(path.generic_string()), lines_(lines),
        content_consulted_(content_consulted) {}

  std::uint32_t Detect(std::string_view first_line) const {
    const std::vector<std::uint32_t> likely = MatchLikelyFiletypes();
    if (!likely.empty()) {
      return PickBySignature(likely, "RuntimeSyntaxRegistry::DetectDefinitionId::FastSignatureScan");
    }
    return PickBySignature(MatchEveryDefinition(first_line),
                           "RuntimeSyntaxRegistry::DetectDefinitionId::GenericSignatureScan");
  }

 private:
  void NoteContentConsulted() const {
    if (content_consulted_ != nullptr) {
      *content_consulted_ = true;
    }
  }

  bool FilenameMatches(std::size_t index) const {
    const Definition& definition = registry_.definitions[index];
    return definition.filename_regex.valid() &&
           RegexMatches(path_text_, definition.filename_regex,
                        DefinitionMatchSlot(registry_, index, kDefinitionSlotFilename));
  }

  std::vector<std::uint32_t> MatchLikelyFiletypes() const {
    const std::span<const std::string_view> filetypes = LikelyFiletypesOf(path_);
    std::vector<std::uint32_t> matches;
    if (filetypes.empty()) {
      return matches;
    }
    util::PerformanceTrace::Scope scope("RuntimeSyntaxRegistry::DetectDefinitionId::FastFilenameMatches");
    for (std::size_t index = 0; index < registry_.plugin_definition_count; ++index) {
      if (FilenameMatches(index)) {
        matches.push_back(static_cast<std::uint32_t>(index + 1));
      }
    }
    for (const std::string_view filetype : filetypes) {
      const auto definition = std::ranges::find(registry_.definitions, filetype, &Definition::filetype);
      const auto index = static_cast<std::size_t>(definition - registry_.definitions.begin());
      if (definition != registry_.definitions.end() && index >= registry_.plugin_definition_count &&
          FilenameMatches(index)) {
        matches.push_back(static_cast<std::uint32_t>(index + 1));
      }
    }
    return matches;
  }

  std::string_view HeaderLine(std::string_view first_line, std::string& window) const {
    if (lines_ == nullptr || lines_->empty()) {
      return first_line;
    }
    NoteContentConsulted();
    return lines_->LineWindow(0, 0, kSignatureDetectLineBytes, window);
  }

  std::vector<std::uint32_t> MatchEveryDefinition(std::string_view first_line) const {
    std::string window;
    const std::string_view header = HeaderLine(first_line, window);
    util::PerformanceTrace::Scope scope("RuntimeSyntaxRegistry::DetectDefinitionId::GenericFilenameHeaderMatches");
    std::vector<std::uint32_t> by_filename;
    std::vector<std::uint32_t> by_header;
    for (std::size_t i = 0; i < registry_.definitions.size(); ++i) {
      const Definition& definition = registry_.definitions[i];
      if (FilenameMatches(i)) {
        by_filename.push_back(static_cast<std::uint32_t>(i + 1));
      } else if (by_filename.empty() && definition.header_regex.valid() &&
                 RegexMatches(header, definition.header_regex,
                              DefinitionMatchSlot(registry_, i, kDefinitionSlotHeader))) {
        by_header.push_back(static_cast<std::uint32_t>(i + 1));
      }
    }
    return by_filename.empty() ? by_header : by_filename;
  }

  bool SignatureMatches(std::uint32_t definition_id) const {
    const Definition* definition = DefinitionById(registry_, definition_id);
    if (definition == nullptr || !definition->signature_regex.valid()) {
      return false;
    }
    const std::size_t slot = DefinitionMatchSlot(registry_, definition_id - 1, kDefinitionSlotSignature);
    const std::size_t line_limit = std::min(lines_->size(), kSignatureDetectLineLimit);
    std::string window;
    for (std::size_t i = 0; i < line_limit; ++i) {
      if (RegexMatches(lines_->LineWindow(i, 0, kSignatureDetectLineBytes, window), definition->signature_regex,
                       slot)) {
        return true;
      }
    }
    return false;
  }

  std::uint32_t PickBySignature(const std::vector<std::uint32_t>& matches, std::string_view scope_label) const {
    if (matches.empty()) {
      return registry_.default_definition_id;
    }
    if (matches.size() == 1 || lines_ == nullptr) {
      return matches.front();
    }
    NoteContentConsulted();
    util::AddPerformanceCounter(util::PerfCounterId::EditorFiletypeSignatureScans);
    util::PerformanceTrace::Scope scope(scope_label);
    const auto signed_match =
        std::ranges::find_if(matches, [this](std::uint32_t id) { return SignatureMatches(id); });
    return signed_match != matches.end() ? *signed_match : matches.front();
  }

  const Registry& registry_;
  const std::filesystem::path& path_;
  std::string path_text_;
  const LineSpan* lines_;
  bool* content_consulted_;
};

std::uint32_t DetectDefinitionId(const Registry& registry, const std::filesystem::path& path, const LineSpan* lines,
                                 std::string_view first_line, bool* content_consulted = nullptr) {
  return DefinitionDetector(registry, path, lines, content_consulted).Detect(first_line);
}

}

static std::shared_mutex& RegistryMutex() {
  static std::shared_mutex mutex;
  return mutex;
}

RuntimeSyntaxReloadResult ReloadDefinitions(
    const std::vector<RuntimeSyntaxDefinitionData>& definitions,
    std::vector<std::string>* errors) {
  std::vector<std::string> local_errors;
  std::size_t loaded_runtime_definition_count = 0;
  {
    std::unique_lock<std::shared_mutex> lock(RegistryMutex());
    BuildOutput build = BuildRegistry(definitions, &local_errors);
    loaded_runtime_definition_count = build.loaded_runtime_definition_count;
    MutableRegistry() = std::move(build.registry);
    ++MutableRegistryRevision();
  }
  if (errors != nullptr) {
    *errors = local_errors;
  }
  return RuntimeSyntaxReloadResult{
      .built_in_definition_count = kGeneratedDefinitionCount,
      .plugin_definition_count = loaded_runtime_definition_count,
      .error_count = local_errors.size(),
  };
}

namespace {

struct WarmThreadHolder {
  std::thread thread;
  ~WarmThreadHolder() {
    if (thread.joinable()) {
      thread.join();
    }
  }
};

std::thread& WarmThread() {
  static WarmThreadHolder holder;
  return holder.thread;
}

}

void WarmInBackground() {
  std::thread& thread = WarmThread();
  if (thread.joinable()) {
    return;
  }
  thread = std::thread([]() {
    util::NameCurrentThread("syntax-warm");
    util::PerformanceTrace::Scope perf_scope("RuntimeSyntaxRegistry::WarmInBackground");
    (void)BuiltInRegistry();
  });
}

void EnsureInitialized() {
  util::PerformanceTrace::Scope perf_scope("RuntimeSyntaxRegistry::EnsureInitialized");
  if (std::thread& thread = WarmThread(); thread.joinable()) {
    thread.join();
  }
  (void)BuiltInRegistry();
}

std::size_t RegistryRevision() {
  return MutableRegistryRevision().load(std::memory_order_acquire);
}

SyntaxState DetectState(const std::filesystem::path& path, LineSpan lines, bool* content_consulted) {
  util::PerformanceTrace::Scope perf_scope("RuntimeSyntaxRegistry::DetectState");
  if (content_consulted != nullptr) {
    *content_consulted = false;
  }
  const Registry& registry = GetRegistry();
  return SyntaxState{
      .definition_id = DetectDefinitionId(registry, path, &lines, {}, content_consulted),
  };
}

SyntaxState DetectState(const std::filesystem::path& path, std::string_view text) {
  const std::vector<std::string_view> head =
      util::SplitLineViews(text, kSignatureDetectLineLimit);
  return DetectState(path, LineSpan(head));
}

std::string DetectFiletype(const std::filesystem::path& path, LineSpan lines,
                           bool* content_consulted) {
  if (content_consulted != nullptr) {
    *content_consulted = false;
  }
  const Registry& registry = GetRegistry();
  const std::uint32_t definition_id =
      DetectDefinitionId(registry, path, &lines, {}, content_consulted);
  const Definition* definition = DefinitionById(registry, definition_id);
  return definition == nullptr ? std::string{} : definition->filetype;
}

std::string DetectFiletype(const std::filesystem::path& path) {
  const Registry& registry = GetRegistry();
  const std::uint32_t definition_id = DetectDefinitionId(registry, path, nullptr, {});
  const Definition* definition = DefinitionById(registry, definition_id);
  return definition == nullptr ? std::string{} : definition->filetype;
}

std::vector<std::string> FiletypeNames() {
  const Registry& registry = GetRegistry();
  std::vector<std::string> names;
  names.reserve(registry.definitions.size());
  for (const Definition& definition : registry.definitions) {
    if (!definition.filetype.empty()) {
      names.push_back(definition.filetype);
    }
  }
  std::sort(names.begin(), names.end());
  names.erase(std::unique(names.begin(), names.end()), names.end());
  return names;
}

SyntaxState StateForFiletype(std::string_view filetype) {
  const Registry& registry = GetRegistry();
  if (filetype != kPlainTextFiletype) {
    for (std::size_t i = 0; i < registry.definitions.size(); ++i) {
      if (registry.definitions[i].filetype == filetype) {
        return SyntaxState{.definition_id = static_cast<std::uint32_t>(i + 1)};
      }
    }
  }
  return SyntaxState{.definition_id = kPlainTextDefinitionId};
}

void CompileDefinition(std::uint32_t definition_id) {
  std::shared_lock<std::shared_mutex> lock(RegistryMutex());
  EnsureDefinitionCompiled(GetRegistry(), definition_id);
}

HighlightedLine HighlightLine(std::string_view line,
                              const std::filesystem::path& path,
                              const SyntaxState& state,
                              std::string_view first_line) {
  HighlightedLine result;
  result.end_state = HighlightLineInto(line, path, state, &result.tokens, first_line);
  return result;
}

SyntaxState HighlightLineInto(std::string_view line,
                              const std::filesystem::path& path,
                              const SyntaxState& state,
                              std::vector<SyntaxTokenKind>* tokens,
                              std::string_view first_line) {
  util::PerformanceTrace::Scope perf_scope("RuntimeSyntaxRegistry::HighlightLine");
  const Registry& registry = GetRegistry();

  const std::uint32_t definition_id =
      state.definition_id != 0 ? state.definition_id
                               : DetectDefinitionId(registry, path, nullptr, first_line);

  SyntaxState end_state{};
  end_state.definition_id = definition_id;
  if (definition_id == kPlainTextDefinitionId) {
    tokens->clear();
    return end_state;
  }
  const bool resume = state.definition_id == definition_id && state.region_depth > 0;
  if (line.size() > kMaxHighlightLineBytes || (line.empty() && !resume)) {
    tokens->clear();
    if (resume) {
      end_state = state;
    }
    return end_state;
  }

  if (tokens->capacity() < line.size()) {
    tokens->reserve(std::bit_ceil(std::max<std::size_t>(line.size(), 64)));
  }
  tokens->assign(line.size(), SyntaxTokenKind::Plain);

  HighlightLineScoped(registry, definition_id, resume ? state.region_stack : nullptr,
                      resume ? state.region_depth : 0, line, *tokens, &end_state,
                      true);
  return end_state;
}

SyntaxState AdvanceState(std::string_view line,
                         const std::filesystem::path& path,
                         const SyntaxState& state,
                         std::string_view first_line) {
  util::PerformanceTrace::Scope perf_scope("RuntimeSyntaxRegistry::AdvanceState");
  const Registry& registry = GetRegistry();
  const std::uint32_t definition_id =
      state.definition_id != 0 ? state.definition_id
                               : DetectDefinitionId(registry, path, nullptr, first_line);
  SyntaxState end_state{};
  end_state.definition_id = definition_id;
  if (definition_id == kPlainTextDefinitionId) {
    return end_state;
  }
  const bool resume = state.definition_id == definition_id && state.region_depth > 0;
  if (line.size() > kMaxHighlightLineBytes || (line.empty() && !resume)) {
    if (resume) {
      end_state = state;
    }
    return end_state;
  }

  std::vector<SyntaxTokenKind> no_tokens;
  HighlightLineScoped(registry, definition_id, resume ? state.region_stack : nullptr,
                      resume ? state.region_depth : 0, line, no_tokens, &end_state,
                      false);
  return end_state;
}

}

namespace microide::editor {

HighlightPrefetchResult ComputeHighlightPrefetch(const HighlightPrefetchRequest& request) {
  HighlightPrefetchResult result;
  result.viewport = request.viewport;
  result.content_revision = request.content_revision;
  result.syntax_revision = request.syntax_revision;
  result.highlight_generation = request.highlight_generation;
  result.start_state_exact = request.start_state_exact;
  result.start_line = request.start_line;
  result.tokens.reserve(request.lines.size());
  result.end_states.reserve(request.lines.size());

  std::shared_lock<std::shared_mutex> lock(runtime_syntax::RegistryMutex());
  SyntaxState state = request.start_state;
  for (const std::string& line : request.lines) {
    HighlightedLine highlighted = SyntaxHighlighter::HighlightLine(line, request.path, state);
    state = highlighted.end_state;
    result.tokens.push_back(std::move(highlighted.tokens));
    result.end_states.push_back(state);
  }
  return result;
}

HighlightCheckpointResult ComputeHighlightCheckpoints(const HighlightCheckpointRequest& request) {
  HighlightCheckpointResult result;
  result.viewport = request.viewport;
  result.content_revision = request.content_revision;
  result.syntax_revision = request.syntax_revision;
  const std::size_t interval = request.checkpoint_interval == 0 ? 1 : request.checkpoint_interval;
  result.first_checkpoint_index = (request.first_line / interval) + 1;
  result.checkpoint_states.reserve(request.lines.size() / interval + 1);

  std::shared_lock<std::shared_mutex> lock(runtime_syntax::RegistryMutex());
  SyntaxState state = request.start_state;
  for (std::size_t i = 0; i < request.lines.size(); ++i) {
    state = SyntaxHighlighter::AdvanceState(request.lines[i], request.path, state);
    const std::size_t next_line = request.first_line + i + 1;
    if (next_line % interval == 0) {
      result.checkpoint_states.push_back(state);
    }
  }
  return result;
}

}
