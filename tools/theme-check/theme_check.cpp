#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "render/ThemeFile.h"
#include "render/ThemeGate.h"
#include "util/TextFileIO.h"

namespace {

bool CheckFile(const std::filesystem::path& path) {
  const std::string name = path.filename().string();
  const std::optional<std::string> text = microide::util::ReadTextFile(path);
  if (!text.has_value()) {
    std::printf("%s: cannot be read\n", name.c_str());
    return false;
  }
  std::string reason;
  const std::optional<microide::render::ThemeDefinition> definition = microide::render::ParseThemeFile(*text, &reason);
  if (!definition.has_value()) {
    std::printf("%s: refused: %s\n", name.c_str(), reason.c_str());
    return false;
  }
  const std::vector<microide::render::ThemeGateFailure> failures = microide::render::CheckThemeGate(*definition);
  for (const microide::render::ThemeGateFailure& failure : failures) {
    std::printf("%s: %s\n", name.c_str(), microide::render::DescribeThemeGateFailure(failure).c_str());
  }
  std::printf("%s: %zu failing %s\n", name.c_str(), failures.size(), failures.size() == 1 ? "pair" : "pairs");
  return failures.empty();
}

}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: microide_theme_check <file.theme>...\n");
    return 2;
  }
  bool all_pass = true;
  for (int index = 1; index < argc; ++index) {
    all_pass = CheckFile(argv[index]) && all_pass;
  }
  return all_pass ? 0 : 1;
}
