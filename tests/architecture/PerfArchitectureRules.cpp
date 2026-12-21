#include "architecture/PerfArchitectureRules.h"

#include "architecture/ArchitectureRuleFixtures.h"

#include "TestSupport.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <optional>
#include <utility>

namespace microide::tests::architecture {

namespace {

constexpr std::string_view kNotGated = ".baseline_gated = false";

struct RegistrationMacro {
  std::string name;
  std::size_t begin = 0;
  std::size_t end = 0;
  bool baseline_gated = true;
};

bool IsIdentifierChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

std::string Trimmed(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
    text.remove_suffix(1);
  }
  return std::string(text);
}

std::size_t DefineEnd(const std::string& text, std::size_t at) {
  for (std::size_t newline = text.find('\n', at); newline != std::string::npos;
       newline = text.find('\n', newline + 1)) {
    if (newline == 0 || text[newline - 1] != '\\') {
      return newline;
    }
  }
  return text.size();
}

std::vector<RegistrationMacro> FindRegistrationMacros(const std::string& text) {
  std::vector<RegistrationMacro> macros;
  constexpr std::string_view kDefine = "#define ";
  for (std::size_t at = text.find(kDefine); at != std::string::npos; at = text.find(kDefine, at + 1)) {
    const std::size_t end = DefineEnd(text, at);
    const std::string_view body(text.data() + at, end - at);
    const std::size_t open = body.find('(');
    if (body.find("ScenarioRegistration") == std::string_view::npos || open == std::string_view::npos) {
      continue;
    }
    const std::size_t first_param_end = body.find_first_of(",)", open);
    const std::string param = Trimmed(body.substr(open + 1, first_param_end - open - 1));
    if (body.find(".name = #" + param) == std::string_view::npos) {
      continue;
    }
    macros.push_back(RegistrationMacro{.name = Trimmed(body.substr(kDefine.size(), open - kDefine.size())),
                                       .begin = at,
                                       .end = end,
                                       .baseline_gated = body.find(kNotGated) == std::string_view::npos});
  }
  return macros;
}

bool InsideAny(const std::vector<RegistrationMacro>& macros, std::size_t at) {
  return std::ranges::any_of(macros, [at](const RegistrationMacro& macro) { return at >= macro.begin && at < macro.end; });
}

std::vector<std::size_t> RegistrationSites(const std::string& text, const std::vector<RegistrationMacro>& macros) {
  std::vector<std::size_t> sites;
  for (const std::string_view needle : {std::string_view("ScenarioRegistration g_"),
                                        std::string_view("RegisterScenario(Scenario{")}) {
    for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
      if (!InsideAny(macros, at)) {
        sites.push_back(at);
      }
    }
  }
  std::ranges::sort(sites);
  return sites;
}

std::optional<PerfScenarioSite> ReadSite(const std::string& text, std::size_t site, std::size_t limit) {
  constexpr std::string_view kName = ".name = \"";
  const std::size_t name_at = text.find(kName, site);
  if (name_at == std::string::npos || name_at >= limit) {
    return std::nullopt;
  }
  const std::size_t begin = name_at + kName.size();
  const std::size_t close = text.find('"', begin);
  if (close == std::string::npos || close >= limit) {
    return std::nullopt;
  }
  const std::size_t run_at = std::min(text.find(".run =", close), limit);
  const std::string_view fields(text.data() + site, run_at - site);
  return PerfScenarioSite{.name = text.substr(begin, close - begin),
                          .baseline_gated = fields.find(kNotGated) == std::string_view::npos,
                          .line = LineNumberAt(text, site)};
}

void AddMacroInvocations(const std::string& text, const RegistrationMacro& macro, PerfScenarioScan& scan) {
  const std::string call = macro.name + "(";
  for (std::size_t at = text.find(call); at != std::string::npos; at = text.find(call, at + 1)) {
    if ((at >= macro.begin && at < macro.end) || (at > 0 && IsIdentifierChar(text[at - 1]))) {
      continue;
    }
    const std::size_t begin = at + call.size();
    const std::size_t end = text.find_first_of(",)", begin);
    std::string name = end == std::string::npos ? std::string() : Trimmed(std::string_view(text).substr(begin, end - begin));
    if (name.empty() || !std::ranges::all_of(name, IsIdentifierChar)) {
      scan.unnamed_lines.push_back(LineNumberAt(text, at));
      continue;
    }
    scan.scenarios.push_back(PerfScenarioSite{
        .name = std::move(name), .baseline_gated = macro.baseline_gated, .line = LineNumberAt(text, at)});
  }
}

}

PerfScenarioScan ScanPerfScenarios(const std::string& text) {
  PerfScenarioScan scan;
  const std::vector<RegistrationMacro> macros = FindRegistrationMacros(text);
  const std::vector<std::size_t> sites = RegistrationSites(text, macros);
  for (std::size_t i = 0; i < sites.size(); ++i) {
    const std::size_t limit = i + 1 < sites.size() ? sites[i + 1] : text.size();
    if (std::optional<PerfScenarioSite> site = ReadSite(text, sites[i], limit)) {
      scan.scenarios.push_back(std::move(*site));
    } else {
      scan.unnamed_lines.push_back(LineNumberAt(text, sites[i]));
    }
  }
  for (const RegistrationMacro& macro : macros) {
    AddMacroInvocations(text, macro, scan);
  }
  return scan;
}

RuleResult CheckEveryGatedPerfScenarioHasABaseline(const std::filesystem::path& repo_root) {
  RuleResult result;
  result.label = "every baseline-gated perf scenario has a committed baseline, and every baseline a scenario";
  result.hard_fail = true;
  const std::filesystem::path perf = repo_root / "tests/perf";
  const std::filesystem::path baselines = perf / "baselines";
  if (!RequireRuleTarget(result, perf) || !RequireRuleTarget(result, baselines)) {
    return result;
  }
  std::map<std::string, Violation> gated;
  for (const std::filesystem::path& file : SourceFilesUnder(perf)) {
    const PerfScenarioScan scan = ScanPerfScenarios(ReadText(file));
    for (const std::size_t line : scan.unnamed_lines) {
      result.violations.push_back(Violation{
          .path = file,
          .line = line,
          .message = "a perf scenario registration whose name this rule cannot read: give it a literal .name, "
                     "or teach ScanPerfScenarios its form",
      });
    }
    for (const PerfScenarioSite& site : scan.scenarios) {
      if (site.baseline_gated) {
        gated.emplace(site.name, Violation{.path = file, .line = site.line, .message = site.name});
      }
    }
  }
  if (gated.empty()) {
    result.missing_targets.push_back(Violation{
        .path = perf,
        .line = 1,
        .message = "no baseline-gated perf scenario was found, so this rule checks nothing: a registration form "
                   "changed and ScanPerfScenarios no longer reads it",
    });
    return result;
  }
  for (const auto& [name, where] : gated) {
    if (!std::filesystem::exists(baselines / (name + ".json"))) {
      result.violations.push_back(Violation{
          .path = where.path,
          .line = where.line,
          .message = "perf scenario " + name + " is baseline-gated but tests/perf/baselines/" + name +
                     ".json is not committed, and microide_perf refuses to run without it: record it with "
                     "--update-baseline (dev-docs/performance/perf-harness.md)",
      });
    }
  }
  for (const auto& entry : std::filesystem::directory_iterator(baselines)) {
    if (entry.path().extension() == ".json" && !gated.contains(entry.path().stem().string())) {
      result.violations.push_back(Violation{
          .path = entry.path(),
          .line = 1,
          .message = "a baseline for no baseline-gated perf scenario, which microide_perf refuses as stale: "
                     "remove it or restore its scenario",
      });
    }
  }
  return result;
}

void RunPerfBaselineRuleFixtures() {
  TemporaryDirectory fixture;
  const std::filesystem::path& root = fixture.path();
  std::filesystem::create_directories(root / "tests/perf/baselines");
  WriteFile(root / "tests/perf/Scenarios.cpp",
            "const ScenarioRegistration g_plain({\n"
            "    .name = \"plain\",\n"
            "    .run = [](ScenarioContext& context) { Options{.name = \"not_a_scenario\"}; },\n"
            "});\n"
            "const ScenarioRegistration g_wrapped({Scenario{\n"
            "    .name = \"wrapped\",\n"
            "    .run = RunWrapped,\n"
            "}});\n"
            "const ScenarioRegistration g_advisory({\n"
            "    .name = \"advisory\",\n"
            "    .baseline_gated = false,\n"
            "    .run = RunAdvisory,\n"
            "});\n"
            "void RegisterMore() {\n"
            "  PerfHarness::RegisterScenario(Scenario{\n"
            "      .name = \"registered\",\n"
            "      .run = RunRegistered,\n"
            "  });\n"
            "}\n"
            "#define REGISTER_FAMILY(NAME, RUNNER)            \\\n"
            "  const ScenarioRegistration g_family_##NAME({   \\\n"
            "      .name = #NAME,                             \\\n"
            "      .baseline_gated = true,                    \\\n"
            "      .run = RUNNER,                             \\\n"
            "  })\n"
            "REGISTER_FAMILY(family_one, RunOne);\n"
            "REGISTER_FAMILY(family_two,\n"
            "                RunTwo);\n");
  for (const std::string_view name : {"plain", "wrapped", "registered", "family_one", "family_two"}) {
    WriteFile(root / "tests/perf/baselines" / (std::string(name) + ".json"), "{}\n");
  }
  const PerfScenarioScan scan = ScanPerfScenarios(ReadText(root / "tests/perf/Scenarios.cpp"));
  Expect(scan.scenarios.size() == 6 && scan.unnamed_lines.empty(),
         "the perf baseline rule reads every registration form: " + std::to_string(scan.scenarios.size()));
  RuleResult good = CheckEveryGatedPerfScenarioHasABaseline(root);
  Expect(good.violations.empty() && good.missing_targets.empty(),
         "the perf baseline rule accepts gated scenarios that each have a baseline, and an advisory one without");

  std::filesystem::remove(root / "tests/perf/baselines/family_two.json");
  RuleResult missing = CheckEveryGatedPerfScenarioHasABaseline(root);
  Expect(missing.violations.size() == 1 && missing.violations.front().message.find("family_two") != std::string::npos,
         "the perf baseline rule flags a gated scenario with no committed baseline");

  WriteFile(root / "tests/perf/baselines/family_two.json", "{}\n");
  WriteFile(root / "tests/perf/baselines/advisory.json", "{}\n");
  RuleResult stale = CheckEveryGatedPerfScenarioHasABaseline(root);
  Expect(stale.violations.size() == 1 && stale.violations.front().path.filename() == "advisory.json",
         "the perf baseline rule flags a baseline no gated scenario owns");

  std::filesystem::remove(root / "tests/perf/baselines/advisory.json");
  WriteFile(root / "tests/perf/More.cpp", "const ScenarioRegistration g_unnamed({\n    .name = kSomeName,\n});\n");
  RuleResult unnamed = CheckEveryGatedPerfScenarioHasABaseline(root);
  Expect(unnamed.violations.size() == 1 && unnamed.violations.front().path.filename() == "More.cpp",
         "the perf baseline rule fails loudly on a registration it cannot name");

  TemporaryDirectory empty;
  Expect(!CheckEveryGatedPerfScenarioHasABaseline(empty.path()).missing_targets.empty(),
         "the perf baseline rule fails loudly when there is no perf tree to scan");
}

}
