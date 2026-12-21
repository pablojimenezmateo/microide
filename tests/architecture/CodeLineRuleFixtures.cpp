#include "architecture/ArchitectureFileScanner.h"
#include "architecture/ArchitectureRuleFixtures.h"
#include "architecture/ArchitectureRuleHelpers.h"

#include "TestSupport.h"

#include <filesystem>
#include <string_view>

namespace microide::tests::architecture {

namespace {

void RunCodeLineCountFixtures() {
  Expect(CountCodeLines("auto ns = 1'000'000'000;\nint a = 1;\nint b = 2;\n") == 3,
         "a digit separator does not open a character literal that hides the lines after it");
  Expect(CountCodeLines("auto h = 0xFF'FF;\nauto c = u8'x';\nint a = 1;\n") == 3,
         "a separator in a hex literal and a prefixed character literal both leave the next lines counted");
  Expect(CountCodeLines("char q = '\\'';\n// gone\nint a = 1;\n") == 2,
         "an escaped quote in a character literal still closes it");
}

void RunCodeLineCapFixtures() {
  TemporaryDirectory temp_dir;
  const std::filesystem::path& root = temp_dir.path();
  constexpr std::string_view kTarget = "src/project/Capped.cpp";
  WriteFile(root / kTarget, "int a = 1;\n// note\n\nint b = 2;\n");
  const RuleResult at_cap = CheckShellFileSize(root, kTarget, 2);
  Expect(at_cap.violations.empty() && at_cap.missing_targets.empty(), "a file at its cap passes");
  Expect(!CheckShellFileSize(root, kTarget, 1).violations.empty(), "a file over its cap fails");
  std::filesystem::remove(root / kTarget);
  Expect(!CheckShellFileSize(root, kTarget, 2).missing_targets.empty(),
         "a capped file that moved is reported instead of counting as zero lines");
}

}

void RunCodeLineRuleFixtures() {
  RunCodeLineCountFixtures();
  RunCodeLineCapFixtures();
}

}
