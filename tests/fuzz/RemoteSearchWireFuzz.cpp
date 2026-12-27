#include "project/remote/RemoteSearchWire.h"
#include "util/JsonValue.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace remote = microide::project::remote;
namespace util = microide::util;

void CheckResults(const util::JsonValue& json) {
  std::vector<microide::project::ProjectSearchResult> results(1);
  std::size_t searched = 0;
  std::size_t total = 0;
  if (!remote::ParseSearchResults(json, results, &searched, &total)) {
    if (results.size() != 1) {
      std::abort();
    }
    return;
  }
  results.erase(results.begin());
  for (const auto& result : results) {
    const std::string normal = result.relative_path.lexically_normal().generic_string();
    if (result.relative_path.is_absolute() || normal == ".." || normal.starts_with("../") ||
        result.match_preview_start > result.preview.size() ||
        result.match_preview_length > result.preview.size() - result.match_preview_start) {
      std::abort();
    }
  }
  std::vector<microide::project::ProjectSearchResult> again;
  if (!remote::ParseSearchResults(remote::SearchResultsJson(results, searched, total), again, &searched, &total) ||
      again.size() != results.size()) {
    std::abort();
  }
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::optional<util::JsonValue> json =
      util::ParseJson(std::string_view(reinterpret_cast<const char*>(data), size));
  if (!json.has_value()) {
    return 0;
  }
  CheckResults(*json);
  std::string error;
  if (const auto request = remote::ParseSearchRunParams(*json, &error)) {
    const auto again = remote::ParseSearchRunParams(remote::SearchRunParams(request->first, request->second), &error);
    if (!again.has_value() || again->first != request->first ||
        again->second.include_globs != request->second.include_globs ||
        again->second.exclude_globs != request->second.exclude_globs) {
      std::abort();
    }
  }
  (void)remote::ParseSearchCompletion(*json);
  return 0;
}
