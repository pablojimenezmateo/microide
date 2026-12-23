#include "project/WriteExpectation.h"

#include <algorithm>
#include <string>
#include <utility>

namespace microide::project {

namespace {

class ChangedUnseenCategory final : public std::error_category {
 public:
  const char* name() const noexcept override { return "microide.write"; }
  std::string message(int) const override { return "it changed on disk meanwhile; it was left as it is"; }
};

}

std::error_code ChangedUnseenError() {
  static const ChangedUnseenCategory category;
  return {1, category};
}

WriteExpectation WriteExpectation::Seen(std::vector<util::FileSignature> seen) {
  WriteExpectation expect(Kind::Seen);
  expect.seen_ = std::move(seen);
  return expect;
}

std::error_code WriteExpectation::Check(const std::filesystem::path& path) const {
  if (kind_ != Kind::Seen) {
    return {};
  }
  const util::FileSignature current = util::StatFileSignature(path);
  if (!current.exists && !current.error) {
    return {};
  }
  const bool known = !current.error && std::ranges::any_of(seen_, [&](const util::FileSignature& seen) {
    return util::DiskHoldsSeenContent(path, current, seen);
  });
  return known ? std::error_code{} : ChangedUnseenError();
}

}
